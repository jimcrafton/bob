#include "import/metadataImporter.h"

#include "import/importNames.h"

// microsoft/winmd includes <windows.h>, whose min and max macros std::min and std::max can't share.
#define NOMINMAX
#include <winmd_reader.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <map>
#include <optional>
#include <set>
#include <sstream>

namespace bob::import {

namespace {

using namespace winmd::reader;

constexpr uint16_t paramIn = 0x1;
constexpr uint16_t paramOut = 0x2;
constexpr uint16_t paramOptional = 0x10;
constexpr uint32_t typeInterface = 0x20;
constexpr uint32_t typeLayoutMask = 0x18;
constexpr uint32_t typeExplicitLayout = 0x10;
// What a wrapper fails with when a method succeeds but hands back no object: a constant
// every module with COM classes gets.
constexpr const char* pointerError = "E_POINTER";
constexpr const char* pointerErrorValue = "-2147467261";
// What an owning function fails with when Windows gives no reason.
constexpr const char* generalError = "E_FAIL";
constexpr const char* generalErrorValue = "-2147467259";
constexpr uint16_t supportsLastError = 0x0040;

// microsoft/winmd has no accessors for the ImplMap and ModuleRef tables.
struct ModuleRow : ModuleRef {
    explicit ModuleRow(const ModuleRef& row) : ModuleRef(row) {}
    std::string name() const { return std::string(get_string(0)); }
};

struct ImplRow : ImplMap {
    explicit ImplRow(const ImplMap& row) : ImplMap(row) {}
    // The MethodDef row this P/Invoke entry is for, or UINT32_MAX.
    uint32_t method() const
    {
        uint32_t value = get_value<uint32_t>(1);
        return (value & 1) == 1 ? (value >> 1) - 1 : UINT32_MAX;
    }
    std::string entry() const { return std::string(get_string(2)); }
    bool setsLastError() const { return (get_value<uint16_t>(0) & supportsLastError) != 0; }
    std::string module() const { return ModuleRow(get_database().ModuleRef[get_value<uint32_t>(3) - 1]).name(); }
};

std::string lowered(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool anyMatch(const std::vector<std::string>& patterns, const std::string& name)
{
    return std::any_of(patterns.begin(), patterns.end(), [&](const std::string& pattern) { return matchesPattern(pattern, name); });
}

template <typename Range>
bool hasAttribute(const Range& attributes, std::string_view name)
{
    for (const CustomAttribute& attribute : attributes) {
        if (attribute.TypeNamespaceAndName().second == name) {
            return true;
        }
    }
    return false;
}

// The fixed arguments of each `name` attribute (most appear once; NativeBitfield repeats).
template <typename Range>
std::vector<std::vector<FixedArgSig>> attributeArguments(const Range& attributes, std::string_view name)
{
    std::vector<std::vector<FixedArgSig>> found;
    for (const CustomAttribute& attribute : attributes) {
        if (attribute.TypeNamespaceAndName().second != name) {
            continue;
        }
        try {
            found.push_back(attribute.Value().FixedArgs());
        }
        catch (...) {
        }
    }
    return found;
}

const ElemSig* element(const FixedArgSig& argument)
{
    return std::get_if<ElemSig>(&argument.value);
}

std::string stringArgument(const FixedArgSig& argument)
{
    const ElemSig* value = element(argument);
    if (value == nullptr) {
        return {};
    }
    if (auto text = std::get_if<std::string_view>(&value->value)) {
        return std::string(*text);
    }
    return {};
}

bool integerArgument(const FixedArgSig& argument, int64_t& out)
{
    const ElemSig* value = element(argument);
    if (value == nullptr) {
        return false;
    }
    return std::visit(
        [&](auto&& v) {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_integral_v<T> && !std::is_same_v<T, bool>) {
                out = static_cast<int64_t>(v);
                return true;
            }
            else {
                return false;
            }
        },
        value->value);
}

std::string refName(const coded_index<TypeDefOrRef>& type)
{
    if (type.type() == TypeDefOrRef::TypeDef) {
        return std::string(type.TypeDef().TypeNamespace()) + "." + std::string(type.TypeDef().TypeName());
    }
    if (type.type() == TypeDefOrRef::TypeRef) {
        return std::string(type.TypeRef().TypeNamespace()) + "." + std::string(type.TypeRef().TypeName());
    }
    return {};
}

std::string extendsName(const TypeDef& type)
{
    auto base = type.Extends();
    return base ? refName(base) : std::string();
}

// COM interfaces inherit one base (IUnknown at the root).
TypeDef baseInterface(const TypeDef& type)
{
    auto implemented = type.InterfaceImpl();
    return implemented.first != implemented.second ? find(implemented.first.Interface()) : TypeDef{};
}

std::string typeKey(const TypeDef& type)
{
    if (is_nested(type)) {
        return typeKey(type.EnclosingType()) + "/" + std::string(type.TypeName());
    }
    return std::string(type.TypeNamespace()) + "." + std::string(type.TypeName());
}

const char* primitiveName(ElementType type)
{
    switch (type) {
    case ElementType::Boolean:
        return "bool";
    case ElementType::Char:
        return "uint16";
    case ElementType::I1:
        return "int8";
    case ElementType::U1:
        return "uint8";
    case ElementType::I2:
        return "int16";
    case ElementType::U2:
        return "uint16";
    case ElementType::I4:
        return "int32";
    case ElementType::U4:
        return "uint32";
    case ElementType::I8:
    case ElementType::I:
        return "int64";
    case ElementType::U8:
    case ElementType::U:
        return "uint64";
    case ElementType::R4:
        return "real32";
    case ElementType::R8:
        return "real64";
    default:
        return nullptr;
    }
}

uint64_t primitiveSize(ElementType type)
{
    switch (type) {
    case ElementType::Boolean:
    case ElementType::I1:
    case ElementType::U1:
        return 1;
    case ElementType::Char:
    case ElementType::I2:
    case ElementType::U2:
        return 2;
    case ElementType::I4:
    case ElementType::U4:
    case ElementType::R4:
        return 4;
    default:
        return 8;
    }
}

uint64_t alignUp(uint64_t value, uint64_t alignment)
{
    return alignment <= 1 ? value : (value + alignment - 1) / alignment * alignment;
}

bool isGuidRef(const TypeSig::value_type& type)
{
    auto index = std::get_if<coded_index<TypeDefOrRef>>(&type);
    return index != nullptr && refName(*index) == "System.Guid";
}

std::string numberText(const Constant::constant_type& value, bool& ok)
{
    ok = true;
    return std::visit(
        [&](auto&& v) -> std::string {
            using T = std::decay_t<decltype(v)>;
            if constexpr (std::is_same_v<T, bool>) {
                ok = false;
                return {};
            }
            else if constexpr (std::is_same_v<T, char16_t>) {
                return std::to_string(static_cast<uint32_t>(v));
            }
            else if constexpr (std::is_integral_v<T>) {
                return std::to_string(v);
            }
            else if constexpr (std::is_floating_point_v<T>) {
                char text[48];
                std::snprintf(text, sizeof(text), "%.17g", static_cast<double>(v));
                std::string number = text;
                if (number.find_first_of(".en") == std::string::npos) {
                    number += ".0";
                }
                return number;
            }
            else {
                ok = false;
                return {};
            }
        },
        value);
}

enum class Kind { handle, text, alias, enumType, record, interfaceType, delegate, guid };

// A metadata type as the module spells it.
struct Bound {
    Kind kind = Kind::alias;
    std::string name;
    int textUnits = 0;  // text: 16 (PWSTR) or 8 (PSTR)
    uint64_t size = 8;
    uint64_t align = 8;
    bool done = false;
    bool failed = false;
    std::string why;
};

enum class Use { field, pointee, param, callback, result };

// Where a type is spelled: a parameter's flags, and which text a string converts to
// there (16 and/or 8 as a mask; 0 keeps text as pointers).
struct Spot {
    Use use = Use::field;
    uint16_t flags = 0;
    bool isConst = false;
    int convertText = 0;
};

struct MethodParam {
    std::string name;
    uint16_t flags = 0;
    bool isConst = false;
    bool comOut = false;
    bool retVal = false;
    bool sized = false;  // NativeArrayInfo or MemorySize: a buffer, not one value
    const TypeSig* sig = nullptr;
};

// A parameter as a wrapper message takes it, and what the wrapper passes to C for it.
struct WrappedParam {
    std::string type;
    std::string argument;
    std::string prelude;
};

// The class that owns a COM interface's objects (docs/bobimport.md, "COM interfaces").
struct OwnerClass {
    std::string interfaceName;  // as the metadata has it, for the manifest's patterns
    std::string handle;
    std::string name;
    std::string base;
    std::string root;        // the class at the top of the chain, which holds the pointer
    std::string rootHandle;
    bool counted = false;    // reaches IUnknown, so there's a Release to call
    bool anyThread = false;
    bool hasIid = false;
    std::vector<std::string> messages;
};

class Importer {
public:
    Importer(const ImportManifest& manifest, const std::string& manifestName, ImportResult& result)
        : manifest_(manifest), manifestName_(manifestName), result_(result)
    {
    }

    void run();

private:
    void index();
    void bindFunctions();
    void bindTypes();
    void bindConstants();
    void write();

    Bound& bind(const TypeDef& type);
    void bindTypedef(const TypeDef& type, Bound& bound);
    void bindEnum(const TypeDef& type, Bound& bound);
    void bindDelegate(const TypeDef& type, Bound& bound);
    void bindRecord(const TypeDef& type, Bound& bound);
    void bindInterface(const TypeDef& type, Bound& bound);
    void bindInterfaceMethods(const TypeDef& type);
    void addOwnershipMessages(OwnerClass& owner);
    void checkAnyThread();
    void bindFactories();
    void bindFactory(const ImportLibrary& library, const std::string& functionName, const std::string& interfaceName);
    void addAgileReferences();
    bool wrapParam(const MethodParam& param, const std::string& label, int convertText, WrappedParam& out, std::string& why);
    // The end of a wrapper that has C's status in `comStatus` and the object's bits in `comResult`.
    std::string answerObject(const std::string& handle, const OwnerClass* owner) const;
    int textEncoding(const std::string& functionName, const std::vector<MethodParam>& params);
    void bindGuid();

    bool spell(const TypeSig& sig, const Spot& spot, std::string& out, std::string& why, int* text = nullptr);
    bool spellElement(const TypeSig::value_type& type, int pointers, const Spot& spot, std::string& out, std::string& why, int* text);
    bool pointsAtHandle(const TypeSig::value_type& type);
    bool measure(const TypeSig& sig, uint64_t& size, uint64_t& align);
    TypeDef resolve(const TypeSig::value_type& type) const;
    TypeDef findShort(const std::string& name, std::string_view preferredNamespace) const;
    std::vector<MethodParam> paramsOf(const MethodDef& method, const MethodDefSig& signature) const;
    bool spellCFunction(const MethodDef& method, const std::string& self, std::string& out, std::string& why);
    std::string guidText(const std::vector<FixedArgSig>& arguments) const;
    std::string uniqueName(const std::string& wanted, const std::string& key);
    void declare(const std::string& text, bool isRecord);

    const ImportManifest& manifest_;
    const std::string& manifestName_;
    ImportResult& result_;
    std::unique_ptr<cache> cache_;

    std::map<std::string, std::vector<TypeDef>> byShortName_;
    struct Function {
        MethodDef method;
        std::string dll;
        std::string entry;
        bool setsLastError = false;
    };
    // `function CreateFontW owned`: the class for its handle, or an empty name after reporting why there's none.
    std::string bindOwnedHandle(const std::string& functionName, const Function& function, std::vector<int64_t>& invalid);
    bool isUsableAs(const TypeDef& handle, const TypeDef& wanted) const;
    void addFreeImports();
    void addOwningFunction(const ImportLibrary& library, const std::string& name, const std::string& import, const std::string& parameters,
                           const std::string& arguments, const std::string& result, const std::string& owner, const std::vector<int64_t>& invalid,
                           bool setsLastError);
    std::map<std::string, Function> functions_;
    std::map<std::string, Field> apisConstants_;
    std::map<std::string, std::string> enumMembers_;  // name -> value, every enum in the metadata

    std::map<std::string, Bound> bound_;              // type key -> how it's spelled
    std::map<std::string, std::string> nestedNames_;  // nested type key -> `Parent_field`
    std::map<std::string, std::string> nameOwners_;   // bob name -> type key
    std::set<std::string> fullInterfaces_;
    std::set<std::string> mutualHandles_;  // handles whose AlsoUsableFor names one that names them back
    std::map<std::string, std::set<std::string>> slots_;  // interface key -> vtable slot names, inherited ones too
    std::map<std::string, std::set<std::string>> selectors_;  // the same for its class's selectors
    std::map<std::string, OwnerClass> owners_;            // interface key -> its class
    std::vector<std::string> ownerOrder_;                 // bases first
    std::set<std::string> messageNames_;                  // `library getMessageW`, `library makeX`
    std::map<std::string, std::string> functionMessages_;  // C function -> its message's first keyword
    std::vector<std::string> agileMessages_;              // the class AgileReference, when it's written
    struct OwnedHandle {
        std::string name;
        std::vector<std::string> messages;
    };
    std::vector<OwnedHandle> ownedHandles_;
    std::map<std::string, std::vector<std::string>> freeImports_;     // DLL -> functions only a class's destroy calls
    std::map<std::string, std::vector<std::string>> privateMessages_;  // library -> imports its own messages wrap
    bool guidBound_ = false;

    std::vector<std::string> declarations_;
    std::vector<std::pair<std::string, std::string>> constants_;  // name, ` := value`
    std::set<std::string> constantNames_;
    std::vector<std::string> vtables_;
    std::vector<std::pair<std::string, std::vector<std::string>>> extensions_;  // interface -> messages
    std::map<std::string, std::vector<std::string>> messages_;  // library -> imports
    std::map<std::string, std::vector<std::string>> bound_functions_;
};

void Importer::declare(const std::string& text, bool isRecord)
{
    declarations_.push_back(text);
    ++(isRecord ? result_.recordCount : result_.typeCount);
}

std::string Importer::uniqueName(const std::string& wanted, const std::string& key)
{
    auto owner = nameOwners_.find(wanted);
    if (owner == nameOwners_.end() || owner->second == key) {
        nameOwners_[wanted] = key;
        return wanted;
    }
    std::string space = key.substr(0, key.rfind('.'));
    std::string tail = space.substr(space.rfind('.') + 1);
    std::string name = wanted + "_" + tail;
    result_.notes.push_back("'" + key + "' is named '" + name + "': '" + wanted + "' is already '" + owner->second + "'");
    nameOwners_[name] = key;
    return name;
}

void Importer::index()
{
    std::map<uint32_t, ImplRow> imports;
    for (const auto& database : cache_->databases()) {
        for (const ImplMap& row : database.ImplMap) {
            ImplRow impl(row);
            if (impl.method() != UINT32_MAX) {
                imports.emplace(impl.method(), impl);
            }
        }
    }
    for (const auto& [space, members] : cache_->namespaces()) {
        for (const auto& [name, type] : members.types) {
            if (name == "Apis") {
                for (const MethodDef& method : type.MethodList()) {
                    auto impl = imports.find(method.index());
                    if (impl != imports.end()) {
                        functions_.emplace(std::string(method.Name()), Function{method, impl->second.module(), impl->second.entry(), impl->second.setsLastError()});
                    }
                }
                for (const Field& field : type.FieldList()) {
                    if (field.Constant() || hasAttribute(field.CustomAttribute(), "GuidAttribute")) {
                        apisConstants_.emplace(std::string(field.Name()), field);
                    }
                }
                continue;
            }
            byShortName_[std::string(name)].push_back(type);
            // Not TypeDef::is_enum: it reads the base without checking there is one, and interfaces have none.
            if (extendsName(type) == "System.Enum") {
                for (const Field& field : type.FieldList()) {
                    if (field.Flags().Literal() && field.Constant()) {
                        bool ok = false;
                        std::string value = numberText(field.Constant().Value(), ok);
                        if (ok) {
                            enumMembers_.emplace(std::string(field.Name()), value);
                        }
                    }
                }
            }
        }
    }
}

TypeDef Importer::resolve(const TypeSig::value_type& type) const
{
    auto index = std::get_if<coded_index<TypeDefOrRef>>(&type);
    return index != nullptr ? find(*index) : TypeDef{};
}

TypeDef Importer::findShort(const std::string& name, std::string_view preferredNamespace) const
{
    auto found = byShortName_.find(name);
    if (found == byShortName_.end()) {
        return {};
    }
    for (const TypeDef& type : found->second) {
        if (type.TypeNamespace() == preferredNamespace) {
            return type;
        }
    }
    return found->second.front();
}

void Importer::bindGuid()
{
    if (guidBound_) {
        return;
    }
    guidBound_ = true;
    nameOwners_["GUID"] = "System.Guid";
    // C's GUID, with Data4's eight bytes as two little-endian words (the same layout and alignment).
    declare("record GUID { data1: uint32; data2: uint16; data3: uint16; data4: uint32; data5: uint32; }", true);
}

std::string Importer::guidText(const std::vector<FixedArgSig>& arguments) const
{
    std::array<int64_t, 11> parts{};
    if (arguments.size() != parts.size()) {
        return {};
    }
    for (size_t i = 0; i < parts.size(); ++i) {
        if (!integerArgument(arguments[i], parts[i])) {
            return {};
        }
    }
    auto word = [&](size_t first) {
        uint64_t value = 0;
        for (size_t i = 0; i < 4; ++i) {
            value |= (static_cast<uint64_t>(parts[first + i]) & 0xFF) << (8 * i);
        }
        return std::to_string(value);
    };
    return "GUID data1: " + std::to_string(static_cast<uint32_t>(parts[0])) + " data2: " + std::to_string(static_cast<uint16_t>(parts[1])) +
           " data3: " + std::to_string(static_cast<uint16_t>(parts[2])) + " data4: " + word(3) + " data5: " + word(7);
}

Bound& Importer::bind(const TypeDef& type)
{
    std::string key = typeKey(type);
    auto existing = bound_.find(key);
    if (existing != bound_.end()) {
        return existing->second;
    }
    Bound& bound = bound_[key];
    auto nested = nestedNames_.find(key);
    std::string wanted = nested != nestedNames_.end() ? nested->second : std::string(type.TypeName());
    if (is_nested(type) && nested == nestedNames_.end()) {
        wanted = bind(type.EnclosingType()).name + "_" + std::string(type.TypeName());
    }
    bound.name = uniqueName(wanted, key);
    std::string base = extendsName(type);
    if ((type.Flags().value & typeInterface) != 0) {
        bindInterface(type, bound);
    }
    else if (base == "System.Enum") {
        bindEnum(type, bound);
    }
    else if (base == "System.MulticastDelegate") {
        bindDelegate(type, bound);
    }
    else if (base == "System.ValueType" && hasAttribute(type.CustomAttribute(), "NativeTypedefAttribute")) {
        bindTypedef(type, bound);
    }
    else if (base == "System.ValueType") {
        bindRecord(type, bound);
    }
    else {
        bound.failed = true;
        bound.why = "'" + bound.name + "' is a class, which has no C form";
    }
    bound.done = true;
    return bound;
}

void Importer::bindTypedef(const TypeDef& type, Bound& bound)
{
    std::optional<Field> value;
    for (const Field& field : type.FieldList()) {
        if (!field.Flags().Static()) {
            value = field;
            break;
        }
    }
    if (!value) {
        bound.failed = true;
        bound.why = "'" + bound.name + "' has no value";
        return;
    }
    FieldSig signature = value->Signature();
    const TypeSig& sig = signature.Type();
    auto primitive = std::get_if<ElementType>(&sig.Type());
    bool voidPointer = primitive != nullptr && *primitive == ElementType::Void && sig.ptr_count() == 1;
    bool word = primitive != nullptr && (*primitive == ElementType::I || *primitive == ElementType::U) && sig.ptr_count() == 0;
    bool released = hasAttribute(type.CustomAttribute(), "RAIIFreeAttribute") || hasAttribute(type.CustomAttribute(), "InvalidHandleValueAttribute");
    if (voidPointer || (word && released)) {
        // A handle: its own type, and also the handle it stands for (AlsoUsableFor).
        bound.kind = Kind::handle;
        bound.size = 8;
        bound.align = 8;
        std::string inherits;
        auto alsoUsable = attributeArguments(type.CustomAttribute(), "AlsoUsableForAttribute");
        if (!alsoUsable.empty() && !alsoUsable.front().empty()) {
            TypeDef base = findShort(stringArgument(alsoUsable.front().front()), type.TypeNamespace());
            if (base) {
                std::string key = typeKey(type);
                const Bound& baseBound = bind(base);
                if (!baseBound.done) {
                    // HMODULE and HINSTANCE name each other: in C they're one type, so in bob too.
                    mutualHandles_.insert(typeKey(base));
                }
                else if (mutualHandles_.count(key) != 0 && !baseBound.failed && baseBound.kind == Kind::handle) {
                    declare("@[alias] type " + bound.name + " := " + baseBound.name + ";", false);
                    return;
                }
                else if (!baseBound.failed && baseBound.kind == Kind::handle) {
                    inherits = " inherits " + baseBound.name;
                }
            }
        }
        declare("type " + bound.name + " := opaque" + inherits + ";", false);
        return;
    }
    if (primitive != nullptr && sig.ptr_count() == 1 && (*primitive == ElementType::Char || *primitive == ElementType::U1)) {
        bound.kind = Kind::text;
        bound.textUnits = *primitive == ElementType::Char ? 16 : 8;
        return;
    }
    std::string spelled;
    std::string why;
    if (!spell(sig, Spot{}, spelled, why) || !measure(sig, bound.size, bound.align)) {
        bound.failed = true;
        bound.why = "'" + bound.name + "': " + why;
        return;
    }
    bound.kind = Kind::alias;
    if (primitive != nullptr && sig.ptr_count() == 0) {
        declare("@[alias] type " + bound.name + " := " + spelled + ";", false);
        return;
    }
    // A pointer typedef (LPRECT and the like): spelled out where it's used.
    bound.name = spelled;
}

void Importer::bindEnum(const TypeDef& type, Bound& bound)
{
    bound.kind = Kind::enumType;
    std::string storage = "int32";
    for (const Field& field : type.FieldList()) {
        if (!field.Flags().Static()) {
            FieldSig signature = field.Signature();
            if (auto primitive = std::get_if<ElementType>(&signature.Type().Type())) {
                if (const char* name = primitiveName(*primitive)) {
                    storage = name;
                    bound.size = primitiveSize(*primitive);
                    bound.align = bound.size;
                }
            }
            continue;
        }
        if (field.Constant()) {
            bool ok = false;
            std::string value = numberText(field.Constant().Value(), ok);
            std::string name(field.Name());
            if (ok && constantNames_.insert(name).second) {
                constants_.push_back({name, " := " + value});
            }
        }
    }
    declare("@[alias] type " + bound.name + " := " + storage + ";", false);
}

std::vector<MethodParam> Importer::paramsOf(const MethodDef& method, const MethodDefSig& signature) const
{
    std::vector<MethodParam> params;
    auto [first, last] = signature.Params();
    for (auto it = first; it != last; ++it) {
        MethodParam param;
        param.sig = &it->Type();
        param.name = "arg" + std::to_string(params.size());
        params.push_back(param);
    }
    for (const Param& row : method.ParamList()) {
        if (row.Sequence() == 0 || row.Sequence() > params.size()) {
            continue;
        }
        MethodParam& param = params[row.Sequence() - 1];
        param.name = std::string(row.Name());
        param.flags = row.Flags().value;
        param.isConst = hasAttribute(row.CustomAttribute(), "ConstAttribute");
        param.comOut = hasAttribute(row.CustomAttribute(), "ComOutPtrAttribute");
        param.retVal = hasAttribute(row.CustomAttribute(), "RetValAttribute");
        param.sized = hasAttribute(row.CustomAttribute(), "NativeArrayInfoAttribute") || hasAttribute(row.CustomAttribute(), "MemorySizeAttribute");
    }
    return params;
}

bool Importer::spellCFunction(const MethodDef& method, const std::string& self, std::string& out, std::string& why)
{
    MethodDefSig signature = method.Signature();
    std::vector<MethodParam> params = paramsOf(method, signature);
    std::vector<std::string> types;
    if (!self.empty()) {
        types.push_back(self);
    }
    std::string result;
    if (signature.ReturnType()) {
        const TypeSig& returned = signature.ReturnType().Type();
        if (!spell(returned, Spot{Use::result}, result, why)) {
            return false;
        }
        // A COM method returns a struct through a pointer after `this` (MSVC's member ABI).
        TypeDef target = resolve(returned.Type());
        bool structResult = returned.ptr_count() == 0 && (isGuidRef(returned.Type()) || (target && bind(target).kind == Kind::record));
        if (!self.empty() && structResult) {
            types.push_back("[pointer to: " + result + "]?");
            result = "[pointer to: " + result + "]?";
        }
    }
    for (const MethodParam& param : params) {
        std::string spelled;
        if (!spell(*param.sig, Spot{Use::callback, param.flags, param.isConst, 0}, spelled, why)) {
            why = "parameter '" + param.name + "': " + why;
            return false;
        }
        types.push_back(spelled);
    }
    std::string text = "cFunction {";
    for (size_t i = 0; i < types.size(); ++i) {
        text += (i == 0 ? " " : ", ") + types[i];
    }
    if (!result.empty()) {
        text += " -> " + result;
    }
    out = text + " }";
    return true;
}

void Importer::bindDelegate(const TypeDef& type, Bound& bound)
{
    bound.kind = Kind::delegate;
    for (const MethodDef& method : type.MethodList()) {
        if (method.Name() != "Invoke") {
            continue;
        }
        std::string function;
        std::string why;
        if (!spellCFunction(method, "", function, why)) {
            bound.failed = true;
            bound.why = "'" + bound.name + "': " + why;
            return;
        }
        declare("@[alias] type " + bound.name + " := " + function + ";", false);
        return;
    }
    bound.failed = true;
    bound.why = "'" + bound.name + "' has no Invoke";
}

void Importer::bindRecord(const TypeDef& type, Bound& bound)
{
    bound.kind = Kind::record;
    std::string key = typeKey(type);
    bool isUnion = (type.Flags().value & typeLayoutMask) == typeExplicitLayout;
    uint64_t pack = 0;
    for (const auto& layout : type.get_database().ClassLayout) {
        if (layout.Parent() == type) {
            pack = layout.PackingSize();
            break;
        }
    }
    auto fail = [&](const std::string& why) {
        bound.failed = true;
        bound.why = why;
    };
    std::string body;
    std::set<std::string> fieldNames;
    struct Placed {
        uint64_t size;
        uint64_t align;
    };
    std::vector<Placed> placed;
    size_t index = 0;
    int gaps = 0;
    for (const Field& field : type.FieldList()) {
        if (field.Flags().Static()) {
            continue;
        }
        std::string fieldName(field.Name());
        FieldSig signature = field.Signature();
        const TypeSig& sig = signature.Type();
        TypeDef target = resolve(sig.Type());
        if (target && is_nested(target) && typeKey(target.EnclosingType()) == key) {
            nestedNames_.emplace(typeKey(target), bound.name + "_" + fieldName);
        }
        std::string spelled;
        std::string why;
        uint64_t size = 0;
        uint64_t align = 1;
        if (!spell(sig, Spot{}, spelled, why) || !measure(sig, size, align)) {
            return fail("field '" + fieldName + "' of '" + bound.name + "': " + why);
        }
        auto bits = attributeArguments(field.CustomAttribute(), "NativeBitfieldAttribute");
        if (!bits.empty()) {
            if (isUnion) {
                return fail("'" + bound.name + "' is a union with bit-fields, which bob doesn't spell");
            }
            // One storage unit, filled up so the next unit starts where C starts it.
            std::vector<std::tuple<int64_t, int64_t, std::string>> parts;
            for (const auto& arguments : bits) {
                int64_t offset = 0;
                int64_t length = 0;
                if (arguments.size() != 3 || !integerArgument(arguments[1], offset) || !integerArgument(arguments[2], length)) {
                    return fail("'" + bound.name + "' has a bit-field the metadata doesn't describe fully");
                }
                parts.emplace_back(offset, length, stringArgument(arguments[0]));
            }
            std::sort(parts.begin(), parts.end());
            int64_t at = 0;
            int64_t width = static_cast<int64_t>(size * 8);
            for (const auto& [offset, length, name] : parts) {
                if (offset > at) {
                    body += " @[bits: " + std::to_string(offset - at) + "] gap" + std::to_string(++gaps) + ": " + spelled + ";";
                }
                std::string bitName = bobName(name, index);
                while (!fieldNames.insert(bitName).second) {
                    bitName += "_";
                }
                body += " @[bits: " + std::to_string(length) + "] " + bitName + ": " + spelled + ";";
                at = offset + length;
            }
            if (at < width) {
                body += " @[bits: " + std::to_string(width - at) + "] gap" + std::to_string(++gaps) + ": " + spelled + ";";
            }
            placed.push_back({size, align});
            ++index;
            continue;
        }
        std::string name = bobName(fieldName, index);
        while (!fieldNames.insert(name).second) {
            name += "_";
        }
        body += " " + name + ": " + spelled + ";";
        placed.push_back({size, align});
        ++index;
    }
    uint64_t largest = 1;
    uint64_t natural = 0;
    for (const Placed& p : placed) {
        largest = std::max(largest, p.align);
        natural = isUnion ? std::max(natural, p.size) : alignUp(natural, p.align) + p.size;
    }
    std::string attributes = isUnion ? "@[union] " : "";
    bound.align = largest;
    bound.size = alignUp(natural, largest);
    if (pack != 0 && pack < largest) {
        uint64_t packed = 0;
        bool same = true;
        uint64_t at = 0;
        for (const Placed& p : placed) {
            uint64_t naturalAt = alignUp(at, p.align);
            uint64_t packedAt = alignUp(packed, std::min(p.align, pack));
            same = same && naturalAt == packedAt;
            at = naturalAt + p.size;
            packed = packedAt + p.size;
        }
        same = same && alignUp(packed, pack) == bound.size;
        if (isUnion && pack == 1) {
            return fail("'" + bound.name + "' is a packed union, which bob doesn't spell");
        }
        if (pack == 1 && !same) {
            attributes = "@[packed] ";
            bound.align = 1;
            bound.size = packed;
        }
        else if (!same) {
            return fail("'" + bound.name + "' is packed to " + std::to_string(pack) + " bytes, which bob can't spell");
        }
    }
    if (body.empty()) {
        return fail("'" + bound.name + "' has no fields");
    }
    declare(attributes + "record " + bound.name + " {" + body + " }", true);
}

void Importer::bindInterface(const TypeDef& type, Bound& bound)
{
    bound.kind = Kind::interfaceType;
    std::string key = typeKey(type);
    OwnerClass owner;
    owner.interfaceName = std::string(type.TypeName());
    owner.handle = bound.name;
    owner.name = uniqueName(interfaceClassName(bound.name), key + " class");
    owner.root = owner.name;
    owner.rootHandle = owner.handle;
    owner.counted = owner.interfaceName == "IUnknown";
    owner.anyThread = anyMatch(manifest_.anyThread, owner.interfaceName);
    std::string inherits;
    if (TypeDef base = baseInterface(type)) {
        inherits = " inherits " + bind(base).name;
        const OwnerClass& baseOwner = owners_.at(typeKey(base));
        owner.base = baseOwner.name;
        owner.root = baseOwner.root;
        owner.rootHandle = baseOwner.rootHandle;
        owner.counted = baseOwner.counted;
    }
    declare("type " + bound.name + " := opaque" + inherits + ";", false);
    auto guid = attributeArguments(type.CustomAttribute(), "GuidAttribute");
    std::vector<std::string> messages;
    if (!guid.empty()) {
        std::string value = guidText(guid.front());
        if (!value.empty()) {
            bindGuid();
            owner.hasIid = true;
            messages.push_back("@[static] msg iid -> GUID { return " + value + "; }");
        }
    }
    // `none at: 0` traps whatever the contracts setting, where a check may be compiled out.
    messages.push_back("@[static] msg borrowedFrom: (owner: " + owner.name + ") -> " + owner.handle + " {\n        handle := unsafe (" + owner.handle +
                       " fromValue: owner raw value);\n        if handle <> nil {\n            return handle;\n        }\n        none: array of: " +
                       owner.handle + ";\n        return none at: 0;\n    }");
    extensions_.push_back({bound.name, messages});
    addOwnershipMessages(owner);
    owners_.emplace(key, owner);
    ownerOrder_.push_back(key);
    ++result_.interfaceCount;
    if (owner.counted && owner.base.empty()) {
        // Every class needs IUnknown's table, for Release.
        bindInterfaceMethods(type);
    }
}

// How an object gets into its class and out of it: the pointer and its thread (at the root
// of the chain), `raw`, `destroy`, `owning:`, `sharing:` and `from:`.
void Importer::addOwnershipMessages(OwnerClass& owner)
{
    const std::string table = "        comTarget: pointer to: uint64 := comHandle value asPointer;\n        comTable: pointer to: " + owner.rootHandle +
                              "Vtbl := comTarget contents asPointer;\n";
    if (owner.base.empty()) {
        std::string wrongThread = "because: \"a " + std::string("COM object is used or released on another thread than the one it was wrapped on: see 'Threads' in docs/bobimport.md\"");
        std::string sameThread = "check that: comThread value = 0 or comThread = Thread current " + wrongThread + ";";
        owner.messages.push_back("private {\n        comAddress: uint64;\n        comThread: ThreadId;  # the thread it was wrapped on; 0 is any\n"
                                 "        @[static] msg comWrap: (made: " + owner.name + ") at: (address: uint64) pinned: (bool) {\n            made.comAddress := address;\n"
                                 "            if pinned {\n                made.comThread := Thread current;\n            }\n        }\n    }");
        owner.messages.push_back("msg raw -> " + owner.handle + " {\n        " + sameThread + "\n        handle := unsafe (" + owner.handle +
                                 " fromValue: comAddress);\n        if handle <> nil {\n            return handle;\n        }\n        none: array of: " +
                                 owner.handle + ";\n        return none at: 0;\n    }");
        if (owner.counted) {
            owner.messages.push_back("msg destroy {\n        comHandle := unsafe (" + owner.handle +
                                     " fromValue: comAddress);\n        if comHandle <> nil {\n            " + sameThread +
                                     "\n            unsafe {\n                comTarget: pointer to: uint64 := comHandle value asPointer;\n                comTable: pointer to: " +
                                     owner.handle + "Vtbl := comTarget contents asPointer;\n                comTable.release run: comHandle;\n            }\n        }\n    }");
        }
    }
    const std::string wrap = "        made: " + owner.name + ";\n        self comWrap: made at: handle value pinned: " +
                             (owner.anyThread ? "false" : "true") + ";\n        return made;\n    }";
    std::string head = "(handle: " + owner.handle + ") -> " + owner.name + " {\n";
    if (!owner.counted) {
        owner.messages.push_back("@[static] unsafe msg sharing: " + head + wrap);
        return;
    }
    owner.messages.push_back("@[static] unsafe msg owning: " + head + wrap);
    owner.messages.push_back("@[static] unsafe msg sharing: " + head + "        comHandle: " + owner.rootHandle + " := handle;\n" + table +
                             "        comTable.addRef run: comHandle;\n        return " + owner.name + " owning: handle;\n    }");
    if (owner.hasIid) {
        owner.messages.push_back("@[static] unsafe msg from: (other: " + owner.root + ") -> " + owner.name + " {\n        comHandle := other raw;\n" + table +
                                 "        comId := " + owner.handle + " iid;\n        comResult: uint64 := 0;\n"
                                 "        comStatus := comTable.queryInterface run: [comHandle, comId address, comResult address];\n"
                                 "        if comStatus < 0 {\n            fail comStatus;\n        }\n        made := " + owner.handle +
                                 " fromValue: comResult;\n        if made <> nil {\n            return " + owner.name +
                                 " owning: made;\n        }\n        fail " + std::string(pointerError) + ";\n    }");
    }
}

void Importer::checkAnyThread()
{
    for (const std::string& pattern : manifest_.anyThread) {
        bool matched = std::any_of(owners_.begin(), owners_.end(), [&](const auto& entry) { return matchesPattern(pattern, entry.second.interfaceName); });
        if (!matched) {
            result_.errors.push_back("anyThread: no bound COM interface matches '" + pattern + "'");
        }
    }
}

// The interface's own methods as vtable slots after its base's, and a message of its class for each.
void Importer::bindInterfaceMethods(const TypeDef& type)
{
    std::string key = typeKey(type);
    if (!fullInterfaces_.insert(key).second) {
        return;
    }
    Bound& self = bind(type);
    if (self.failed) {
        return;
    }
    std::string baseTable;
    std::set<std::string> slots;
    std::set<std::string> selectors;  // whole selectors, inherited ones too: a repeat would be an override
    if (TypeDef base = baseInterface(type)) {
        bindInterfaceMethods(base);
        baseTable = bind(base).name + "Vtbl";
        slots = slots_[typeKey(base)];
        selectors = selectors_[typeKey(base)];
    }
    OwnerClass& owner = owners_.at(key);
    // Reference counting is the class's own business (addOwnershipMessages).
    bool ownsCounting = owner.counted && owner.base.empty();
    std::string table = self.name + "Vtbl";
    std::string body;
    std::set<std::string> heads;
    std::vector<std::string> wrappers;
    for (const MethodDef& method : type.MethodList()) {
        std::string methodName(method.Name());
        std::string slot = bobName(lowerFirst(methodName), 0);
        while (!slots.insert(slot).second) {
            slot += "_";
        }
        std::string function;
        std::string why;
        if (!spellCFunction(method, self.name, function, why)) {
            body += " " + slot + ": uint64;";
            result_.notes.push_back("method '" + methodName + "' of '" + self.name + "' isn't bound: " + why);
            continue;
        }
        body += " " + slot + ": " + function + "?;";
        if (ownsCounting) {
            continue;
        }

        MethodDefSig signature = method.Signature();
        std::vector<MethodParam> params = paramsOf(method, signature);
        std::string resultType;
        bool hresult = false;
        bool structResult = false;
        if (signature.ReturnType()) {
            const TypeSig& returned = signature.ReturnType().Type();
            spell(returned, Spot{Use::result}, resultType, why);
            TypeDef target = resolve(returned.Type());
            hresult = target && returned.ptr_count() == 0 && target.TypeName() == "HRESULT";
            structResult = returned.ptr_count() == 0 && (isGuidRef(returned.Type()) || (target && bind(target).kind == Kind::record));
        }
        // The last parameter is the answer when C hands back one thing through it.
        bool answers = false;
        std::string answerType;
        bool answerIsHandle = false;
        const OwnerClass* answerOwner = nullptr;
        if (hresult && !params.empty()) {
            const MethodParam& last = params.back();
            TypeDef target = resolve(last.sig->Type());
            bool isInterface = target && (target.Flags().value & typeInterface) != 0;
            if ((last.flags & paramOut) != 0 && (last.flags & paramOptional) == 0 && last.sig->ptr_count() == 1 && !last.sized &&
                ((isInterface && (last.comOut || (last.flags & paramIn) == 0)) || last.retVal)) {
                const auto& pointee = last.sig->Type();
                answers = spellElement(pointee, 0, Spot{Use::pointee}, answerType, why, nullptr);
                answerIsHandle = isInterface || (target && bind(target).kind == Kind::handle);
                if (answers && isInterface) {
                    answerOwner = &owners_.at(typeKey(target));
                }
            }
        }
        size_t taken = answers ? params.size() - 1 : params.size();
        std::vector<std::string> names;
        for (size_t i = 0; i < taken; ++i) {
            names.push_back(params[i].name);
        }
        std::vector<std::string> labels = parameterLabels(names);
        std::string selector = messageName(methodName);
        std::string otherKeywords;
        for (size_t i = 1; i < labels.size(); ++i) {
            otherKeywords += labels[i] + ":";
        }
        std::string head = selector;
        for (int n = 2;; ++n) {
            std::string first = head + (taken == 0 ? "" : ":");
            if (heads.count(first) == 0 && selectors.count(first + otherKeywords) == 0) {
                heads.insert(first);
                selectors.insert(first + otherKeywords);
                break;
            }
            head = selector + std::to_string(n);
        }
        std::string declaration = "unsafe msg " + head;
        std::string prelude;
        std::vector<std::string> arguments = {"comSelf"};
        bool ok = true;
        for (size_t i = 0; i < taken && ok; ++i) {
            WrappedParam wrapped;
            ok = wrapParam(params[i], labels[i], 24, wrapped, why);
            prelude += wrapped.prelude;
            arguments.push_back(wrapped.argument);
            declaration += (i == 0 ? ": (" + labels[i] + ": " : " " + labels[i] + ": (") + wrapped.type + ")";
        }
        if (!ok) {
            result_.notes.push_back("method '" + methodName + "' of '" + self.name + "' has no wrapper: " + why);
            continue;
        }
        std::string slotFunction = "comTable." + slot;
        auto runWith = [&](const std::vector<std::string>& passed) {
            if (passed.empty()) {
                return slotFunction + " run";
            }
            if (passed.size() == 1) {
                return slotFunction + " run: " + passed[0];
            }
            std::string list = slotFunction + " run: [";
            for (size_t i = 0; i < passed.size(); ++i) {
                list += (i == 0 ? "" : ", ") + passed[i];
            }
            return list + "]";
        };
        std::vector<std::string> withResult = arguments;
        withResult.push_back("comResult address");
        std::string call = runWith(arguments);
        std::string callWithResult = runWith(withResult);
        std::string text;
        if (answers) {
            std::string answered = answerIsHandle ? answerType.substr(0, answerType.size() - 1) : answerType;
            declaration += " -> " + (answerOwner != nullptr ? answerOwner->name : answered);
            text += prelude;
            text += answerIsHandle ? "        comResult: uint64 := 0;\n" : "        comResult: " + answerType + ";\n";
            text += "        comStatus := " + callWithResult + ";\n";
            text += answerIsHandle ? answerObject(answered, answerOwner)
                                   : "        if comStatus < 0 {\n            fail comStatus;\n        }\n        return comResult;\n";
        }
        else if (structResult) {
            std::string value = resultType;
            declaration += " -> " + value;
            text += prelude;
            text += "        comResult: " + value + ";\n";
            text += "        " + callWithResult + ";\n";
            text += "        return comResult;\n";
        }
        else if (hresult) {
            // A failure can't be dropped by accident; S_FALSE and other successes are still the answer.
            declaration += " -> " + resultType;
            text += prelude + "        comStatus := " + call + ";\n        if comStatus < 0 {\n            fail comStatus;\n        }\n        return comStatus;\n";
        }
        else if (!resultType.empty()) {
            declaration += " -> " + resultType;
            text += prelude + "        return " + call + ";\n";
        }
        else {
            text += prelude + "        " + call + ";\n";
        }
        wrappers.push_back(declaration + " {\n        comSelf := " + self.name + " borrowedFrom: self;\n        comTarget: pointer to: uint64 := comSelf value asPointer;\n        comTable: pointer to: " +
                           table + " := comTarget contents asPointer;\n" + text + "    }");
    }
    slots_[key] = slots;
    selectors_[key] = selectors;
    vtables_.push_back("record " + table + (baseTable.empty() ? "" : " inherits " + baseTable) + " {" + body + " }");
    owner.messages.insert(owner.messages.end(), wrappers.begin(), wrappers.end());
}

// A manifest that binds RoGetAgileReference gets the class AgileReference, which any task may
// hold, and `resolving:` on each COM class to get the object back on another thread.
void Importer::addAgileReferences()
{
    auto found = functions_.find("RoGetAgileReference");
    if (found == functions_.end()) {
        return;
    }
    std::string library;
    for (const ImportLibrary& candidate : manifest_.libraries) {
        const auto& imported = bound_functions_[candidate.name];
        if (std::find(imported.begin(), imported.end(), found->second.entry) != imported.end()) {
            library = capitalized(candidate.name);
        }
    }
    if (library.empty()) {
        return;
    }
    std::string_view space = found->second.method.Parent().TypeNamespace();
    TypeDef agile = findShort("IAgileReference", space);
    TypeDef unknown = findShort("IUnknown", space);
    MethodDefSig signature = found->second.method.Signature();
    std::vector<std::string> names;
    for (const MethodParam& param : paramsOf(found->second.method, signature)) {
        names.push_back(param.name);
    }
    if (!agile || !unknown || names.size() != 4) {
        result_.notes.push_back("AgileReference isn't written: the metadata doesn't describe RoGetAgileReference as expected");
        return;
    }
    bind(agile);
    bindInterfaceMethods(agile);
    bind(unknown);
    const std::string handle = owners_.at(typeKey(agile)).handle;
    const OwnerClass& root = owners_.at(typeKey(unknown));
    std::vector<std::string> labels = parameterLabels(names);
    const std::string name = uniqueName("AgileReference", "RoGetAgileReference class");
    const std::string table = "comTarget: pointer to: uint64 := comHandle value asPointer;\n";
    // Every field atomic makes the class shareable (docs/semantics.md, "Concurrency").
    agileMessages_ = {
        "private {\n        @[atomic] comAddress: uint64;\n    }",
        "@[static] unsafe msg to: (object: " + root.name + ") -> " + name + " {\n        comId := " + root.handle +
            " iid;\n        comResult: uint64 := 0;\n        comStatus := " + library + " " + functionMessages_["RoGetAgileReference"] + ": AGILEREFERENCE_DEFAULT " + labels[1] +
            ": comId address " + labels[2] + ": object raw " + labels[3] +
            ": comResult address;\n        if comStatus < 0 {\n            fail comStatus;\n        }\n        if comResult = 0 {\n            fail " + pointerError +
            ";\n        }\n        made: " + name + ";\n        made.comAddress := comResult;\n        return made;\n    }",
        "unsafe msg resolve: (id: GUID) -> uint64 {\n        comHandle := " + handle +
            " fromValue: comAddress;\n        if comHandle <> nil {\n            idCopy := id;\n            comResult: uint64 := 0;\n            " + table +
            "            comTable: pointer to: " + handle +
            "Vtbl := comTarget contents asPointer;\n            comStatus := comTable.resolve run: [comHandle, idCopy address, comResult address];\n"
            "            if comStatus < 0 {\n                fail comStatus;\n            }\n            return comResult;\n        }\n        fail " +
            pointerError + ";\n    }",
        "msg destroy {\n        unsafe {\n            comHandle := " + root.handle + " fromValue: comAddress;\n            if comHandle <> nil {\n                " +
            table + "                comTable: pointer to: " + root.handle +
            "Vtbl := comTarget contents asPointer;\n                comTable.release run: comHandle;\n            }\n        }\n    }"};
    for (auto& [key, owner] : owners_) {
        if (owner.counted && owner.hasIid) {
            owner.messages.push_back("@[static] unsafe msg resolving: (reference: " + name + ") -> " + owner.name +
                                     " {\n        comResult := reference resolve: (" + owner.handle +
                                     " iid) ifFailed { [e] fail e; };\n        made := " + owner.handle +
                                     " fromValue: comResult;\n        if made <> nil {\n            return " + owner.name +
                                     " owning: made;\n        }\n        fail " + pointerError + ";\n    }");
        }
    }
}

bool Importer::wrapParam(const MethodParam& param, const std::string& label, int convertText, WrappedParam& out, std::string& why)
{
    TypeDef target = resolve(param.sig->Type());
    bool byValue = (param.flags & paramIn) != 0 && (param.flags & (paramOut | paramOptional)) == 0 && param.isConst && param.sig->ptr_count() == 1 &&
                   !param.sized && (isGuidRef(param.sig->Type()) || (target && bind(target).kind == Kind::record));
    if (byValue) {
        out.prelude = "        " + label + "Copy := " + label + ";\n";
        out.argument = label + "Copy address";
        return spellElement(param.sig->Type(), 0, Spot{Use::field}, out.type, why, nullptr);
    }
    out.argument = label;
    if (!spell(*param.sig, Spot{Use::param, param.flags, param.isConst, convertText}, out.type, why)) {
        return false;
    }
    bool isInterface = target && param.sig->ptr_count() == 0 && !param.sig->is_array() && (target.Flags().value & typeInterface) != 0;
    if (!isInterface) {
        return true;
    }
    const OwnerClass& taking = owners_.at(typeKey(target));
    if (out.type.back() == '?') {
        out.type = taking.name + "?";
        out.argument = label + "Handle";
        out.prelude = "        " + label + "Handle: " + taking.handle + "? := if " + label + " <> nil { " + taking.handle + " borrowedFrom: " + label +
                      " } else { nil };\n";
    }
    else {
        out.type = taking.name;
        out.argument = "(" + taking.handle + " borrowedFrom: " + label + ")";
    }
    return true;
}

std::string Importer::answerObject(const std::string& handle, const OwnerClass* owner) const
{
    std::string value = owner == nullptr ? "made" : owner->name + (owner->counted ? " owning: made" : " sharing: made");
    return "        if comStatus < 0 {\n            fail comStatus;\n        }\n        made := " + handle +
           " fromValue: comResult;\n        if made <> nil {\n            return " + value + ";\n        }\n        fail " + pointerError + ";\n";
}

void Importer::bindFactories()
{
    for (const ImportLibrary& library : manifest_.libraries) {
        for (const ImportFactory& factory : library.factories) {
            for (const std::string& interfaceName : factory.interfaces) {
                bindFactory(library, factory.function, interfaceName);
            }
        }
    }
    addAgileReferences();
    if (!owners_.empty() && constantNames_.insert(pointerError).second) {
        constants_.push_back({pointerError, std::string(" := ") + pointerErrorValue});
    }
}

// `D2d1 makeD2D1Factory: …` beside the C function: the same parameters without the interface's
// GUID and the place for the object, which it answers instead.
void Importer::bindFactory(const ImportLibrary& library, const std::string& functionName, const std::string& interfaceName)
{
    auto error = [&](const std::string& why) { result_.errors.push_back("function '" + functionName + "' makes '" + interfaceName + "': " + why); };
    auto found = functions_.find(functionName);
    const auto& imported = bound_functions_[library.name];
    if (found == functions_.end() || std::find(imported.begin(), imported.end(), found->second.entry) == imported.end()) {
        return error("the function isn't bound");
    }
    const Function& function = found->second;
    TypeDef type = findShort(interfaceName, function.method.Parent().TypeNamespace());
    if (!type || (type.Flags().value & typeInterface) == 0) {
        return error("there's no such COM interface in the metadata");
    }
    bind(type);
    bindInterfaceMethods(type);
    const OwnerClass& owner = owners_.at(typeKey(type));

    MethodDefSig signature = function.method.Signature();
    TypeDef returned = signature.ReturnType() ? resolve(signature.ReturnType().Type().Type()) : TypeDef{};
    if (!returned || returned.TypeName() != "HRESULT") {
        return error("the function doesn't return an HRESULT to fail with");
    }
    std::vector<MethodParam> params = paramsOf(function.method, signature);
    // Where the object goes: a pointer to this very interface, or else to any (`void**`, `IUnknown**`).
    size_t place = params.size();
    size_t anyPlace = params.size();
    size_t idPlace = params.size();
    for (size_t i = 0; i < params.size(); ++i) {
        const MethodParam& param = params[i];
        TypeDef target = resolve(param.sig->Type());
        auto primitive = std::get_if<ElementType>(&param.sig->Type());
        bool out = (param.flags & paramOut) != 0 && !param.sized;
        if (out && param.sig->ptr_count() == 1 && target && typeKey(target) == typeKey(type)) {
            place = i;
        }
        else if (out && ((param.sig->ptr_count() == 2 && primitive != nullptr && *primitive == ElementType::Void) ||
                         (param.sig->ptr_count() == 1 && target && target.TypeName() == "IUnknown"))) {
            anyPlace = i;
        }
        else if (isGuidRef(param.sig->Type()) && param.sig->ptr_count() == 1 && (param.flags & paramOut) == 0 &&
                 lowered(param.name).find("iid") != std::string::npos) {
            idPlace = i;
        }
    }
    if (place != params.size()) {
        // An ID beside a typed place is about something else: RoGetAgileReference's is its argument's.
        idPlace = params.size();
    }
    else {
        place = anyPlace;
        if (place == params.size()) {
            return error("the function hands back no such object");
        }
        if (idPlace == params.size()) {
            return error("the function takes no interface ID, so what it hands back can't be asked for as this interface");
        }
    }
    if (idPlace != params.size() && !owner.hasIid) {
        return error("the metadata has no GUID for the interface");
    }

    int encoding = textEncoding(functionName, params);
    std::vector<std::string> allNames;
    std::vector<std::string> takenNames;
    for (size_t i = 0; i < params.size(); ++i) {
        allNames.push_back(params[i].name);
        if (i != place && i != idPlace) {
            takenNames.push_back(params[i].name);
        }
    }
    std::vector<std::string> cLabels = parameterLabels(allNames);
    std::vector<std::string> labels = parameterLabels(takenNames);
    std::string body = idPlace != params.size() ? "        comId := " + owner.handle + " iid;\n" : "";
    std::string call = capitalized(library.name) + " " + functionMessages_[functionName];
    std::string head = "make" + owner.name;
    std::string parameters;
    size_t next = 0;
    for (size_t i = 0; i < params.size(); ++i) {
        std::string argument = i == place ? "comResult address" : "comId address";
        if (i != place && i != idPlace) {
            const std::string& label = labels[next];
            WrappedParam wrapped;
            std::string why;
            if (!wrapParam(params[i], label, encoding, wrapped, why)) {
                return error(why);
            }
            body += wrapped.prelude;
            argument = wrapped.argument;
            parameters += (next == 0 ? ": (" + label + ": " : " " + label + ": (") + wrapped.type + ")";
            ++next;
        }
        call += (i == 0 ? ": " : " " + cLabels[i] + ": ") + argument;
    }
    std::string unique = head;
    for (int n = 2; !messageNames_.insert(library.name + " " + unique).second; ++n) {
        unique = head + std::to_string(n);
    }
    messages_[library.name].push_back("@[static] unsafe msg " + unique + parameters + " -> " + owner.name + " {\n" + body +
                                      "        comResult: uint64 := 0;\n        comStatus := " + call + ";\n" + answerObject(owner.handle, &owner) + "    }");
}

bool Importer::measure(const TypeSig& sig, uint64_t& size, uint64_t& align)
{
    uint64_t count = 1;
    if (sig.is_array()) {
        for (uint32_t n : sig.array_sizes()) {
            count *= n;
        }
    }
    if (sig.ptr_count() > 0) {
        size = 8 * count;
        align = 8;
        return true;
    }
    const auto& type = sig.Type();
    if (auto primitive = std::get_if<ElementType>(&type)) {
        size = primitiveSize(*primitive) * count;
        align = primitiveSize(*primitive);
        return primitiveName(*primitive) != nullptr;
    }
    if (isGuidRef(type)) {
        size = 16 * count;
        align = 4;
        return true;
    }
    TypeDef target = resolve(type);
    if (!target) {
        return false;
    }
    const Bound& bound = bind(target);
    if (bound.failed) {
        return false;
    }
    size = bound.size * count;
    align = bound.align;
    return true;
}

bool Importer::spell(const TypeSig& sig, const Spot& spot, std::string& out, std::string& why, int* text)
{
    if (sig.is_szarray()) {
        why = "a managed array";
        return false;
    }
    if (sig.is_array()) {
        std::string inner;
        if (!spellElement(sig.Type(), sig.ptr_count(), Spot{Use::field}, inner, why, nullptr)) {
            return false;
        }
        uint64_t count = 1;
        for (uint32_t n : sig.array_sizes()) {
            count *= n;
        }
        if (count == 0) {
            why = "an empty array";
            return false;
        }
        // A C array parameter is a pointer to its first element.
        out = spot.use == Use::field || spot.use == Use::pointee ? "array of: " + grouped(inner) + " by: [0 to: " + std::to_string(count - 1) + "]"
                                                                 : "[pointer to: " + grouped(inner) + "]?";
        return true;
    }
    return spellElement(sig.Type(), sig.ptr_count(), spot, out, why, text);
}

bool Importer::pointsAtHandle(const TypeSig::value_type& type)
{
    TypeDef target = resolve(type);
    if (!target) {
        return false;
    }
    const Bound& bound = bind(target);
    return !bound.failed && (bound.kind == Kind::handle || bound.kind == Kind::interfaceType);
}

bool Importer::spellElement(const TypeSig::value_type& type, int pointers, const Spot& spot, std::string& out, std::string& why, int* text)
{
    if (pointers > 0) {
        auto primitive = std::get_if<ElementType>(&type);
        std::string inner;
        if (primitive != nullptr && *primitive == ElementType::Void) {
            // A `void*` is an address, as bobimport binds it from headers.
            inner = "uint64";
            --pointers;
        }
        else if (pointsAtHandle(type) && (spot.use == Use::param || spot.use == Use::callback)) {
            // A handle C writes through a pointer is stored as its bits: bob has no address of an optional.
            inner = "uint64";
        }
        else if (!spellElement(type, 0, Spot{Use::pointee}, inner, why, nullptr)) {
            return false;
        }
        for (int i = 0; i < pointers; ++i) {
            inner = "[pointer to: " + grouped(inner) + "]?";
        }
        out = inner;
        return true;
    }
    if (auto primitive = std::get_if<ElementType>(&type)) {
        if (*primitive == ElementType::Void && spot.use == Use::result) {
            out.clear();
            return true;
        }
        const char* name = primitiveName(*primitive);
        if (name == nullptr) {
            why = "a type with no C form (element type " + std::to_string(static_cast<int>(*primitive)) + ")";
            return false;
        }
        out = name;
        return true;
    }
    if (isGuidRef(type)) {
        bindGuid();
        out = "GUID";
        return true;
    }
    TypeDef target = resolve(type);
    if (!target) {
        auto index = std::get_if<coded_index<TypeDefOrRef>>(&type);
        why = "'" + (index != nullptr ? refName(*index) : std::string("?")) + "' isn't in the metadata";
        return false;
    }
    Bound& bound = bind(target);
    if (bound.failed) {
        why = bound.why;
        return false;
    }
    bool parameter = spot.use == Use::param || spot.use == Use::callback;
    switch (bound.kind) {
    case Kind::handle:
    case Kind::interfaceType: {
        bool required = parameter && (spot.flags & paramIn) != 0 && (spot.flags & (paramOptional | paramOut)) == 0;
        out = required ? bound.name : bound.name + "?";
        return true;
    }
    case Kind::text:
        if (spot.use == Use::param && spot.isConst && (spot.convertText & bound.textUnits) != 0) {
            out = (spot.flags & paramOptional) != 0 ? "string?" : "string";
            if (text != nullptr) {
                *text = bound.textUnits;
            }
            return true;
        }
        out = bound.textUnits == 16 ? "[pointer to: uint16]?" : "[pointer to: uint8]?";
        return true;
    case Kind::delegate:
        out = bound.name + "?";
        return true;
    case Kind::record:
        if (!bound.done && spot.use != Use::pointee) {
            why = "'" + bound.name + "' contains itself";
            return false;
        }
        out = bound.name;
        return true;
    default:
        out = bound.name;
        return true;
    }
}

// A message has one string encoding: UTF-16 when any parameter is wide text, 0 when none is text.
int Importer::textEncoding(const std::string& functionName, const std::vector<MethodParam>& params)
{
    int encoding = 0;
    if (anyMatch(manifest_.rawStrings, functionName)) {
        return encoding;
    }
    for (const MethodParam& param : params) {
        std::string ignored;
        std::string why;
        int units = 0;
        if (param.isConst && spell(*param.sig, Spot{Use::param, param.flags, true, 24}, ignored, why, &units) && units != 0) {
            encoding = encoding == 16 || units == 16 ? 16 : 8;
        }
    }
    return encoding;
}

// Whether bob converts one handle to the other: itself, or what AlsoUsableFor leads to.
bool Importer::isUsableAs(const TypeDef& handle, const TypeDef& wanted) const
{
    TypeDef type = handle;
    std::set<std::string> seen;
    while (type && seen.insert(typeKey(type)).second) {
        if (typeKey(type) == typeKey(wanted)) {
            return true;
        }
        auto usable = attributeArguments(type.CustomAttribute(), "AlsoUsableForAttribute");
        if (usable.empty() || usable.front().empty()) {
            return false;
        }
        type = findShort(stringArgument(usable.front().front()), type.TypeNamespace());
    }
    return false;
}

std::string Importer::bindOwnedHandle(const std::string& functionName, const Function& function, std::vector<int64_t>& invalid)
{
    auto error = [&](const std::string& why) {
        result_.errors.push_back("function '" + functionName + "' owned: " + why);
        return std::string();
    };
    MethodDefSig signature = function.method.Signature();
    TypeDef type = signature.ReturnType() && signature.ReturnType().Type().ptr_count() == 0 ? resolve(signature.ReturnType().Type().Type()) : TypeDef{};
    if (!type || bind(type).kind != Kind::handle) {
        return error("the function doesn't answer a handle");
    }
    const std::string handle = bind(type).name;
    auto freeOf = [](const auto& attributes) {
        auto found = attributeArguments(attributes, "RAIIFreeAttribute");
        return found.empty() || found.front().empty() ? std::string() : stringArgument(found.front().front());
    };
    const std::string usual = freeOf(type.CustomAttribute());
    std::string freeFunction = usual;
    for (const Param& row : function.method.ParamList()) {
        if (row.Sequence() != 0) {
            continue;
        }
        if (hasAttribute(row.CustomAttribute(), "DoNotReleaseAttribute")) {
            return error("the function only lends its handle, which must not be freed");
        }
        std::string own = freeOf(row.CustomAttribute());
        if (!own.empty()) {
            freeFunction = own;
        }
    }
    for (const auto& arguments : attributeArguments(type.CustomAttribute(), "InvalidHandleValueAttribute")) {
        int64_t value = 0;
        if (!arguments.empty() && integerArgument(arguments.front(), value) && value != 0) {
            invalid.push_back(value);
        }
    }
    if (freeFunction.empty()) {
        return error("the metadata names no function that frees '" + handle + "'");
    }
    // FindFirstFileW's HANDLE is freed by FindClose, so it can't share a class with CloseHandle's.
    const std::string wanted = "Owned" + handle + (freeFunction == usual ? "" : "_" + freeFunction);
    const std::string name = uniqueName(wanted, wanted + " class");
    for (const OwnedHandle& made : ownedHandles_) {
        if (made.name == name) {
            return name;
        }
    }
    auto found = functions_.find(freeFunction);
    if (found == functions_.end()) {
        return error("'" + freeFunction + "', which frees the handle, isn't in the metadata");
    }
    MethodDefSig freeSignature = found->second.method.Signature();
    std::vector<MethodParam> params = paramsOf(found->second.method, freeSignature);
    if (params.size() != 1) {
        return error("'" + freeFunction + "', which frees the handle, takes more than the handle");
    }
    TypeDef taken = params[0].sig->ptr_count() == 0 ? resolve(params[0].sig->Type()) : TypeDef{};
    if (!taken || !isUsableAs(type, taken)) {
        return error("'" + freeFunction + "', which the metadata names to free the handle, doesn't take '" + handle + "'");
    }
    std::string why;
    std::string takenType;
    std::string resultType;
    if (!spell(*params[0].sig, Spot{Use::param, params[0].flags, params[0].isConst, 0}, takenType, why) ||
        (freeSignature.ReturnType() && !spell(freeSignature.ReturnType().Type(), Spot{Use::result}, resultType, why))) {
        return error("'" + freeFunction + "', which frees the handle: " + why);
    }
    std::string dll = lowered(found->second.dll);
    if (dll.size() > 4 && dll.compare(dll.size() - 4, 4, ".dll") == 0) {
        dll.resize(dll.size() - 4);
    }
    auto& imports = freeImports_[dll];
    if (std::find(imports.begin(), imports.end(), found->second.entry) == imports.end()) {
        imports.push_back(found->second.entry);
    }

    OwnedHandle owned;
    owned.name = name;
    owned.messages = {
        "private {\n        winAddress: uint64;\n        @[extern: \"C\", symbol: \"" + found->second.entry + "\"] msg winFree: (handle: " + takenType + ")" +
            (resultType.empty() ? "" : " -> " + resultType) + ";\n    }",
        "@[static] unsafe msg owning: (handle: " + handle + ") -> " + name + " {\n        made: " + name +
            ";\n        made.winAddress := handle value;\n        return made;\n    }",
        "msg raw -> " + handle + " {\n        handle := unsafe (" + handle +
            " fromValue: winAddress);\n        if handle <> nil {\n            return handle;\n        }\n        none: array of: " + handle +
            ";\n        return none at: 0;\n    }",
        "unsafe msg detach -> " + handle + " {\n        handle := self raw;\n        winAddress := 0;\n        return handle;\n    }",
        "msg destroy {\n        handle := unsafe (" + handle + " fromValue: winAddress);\n        if handle <> nil {\n            unsafe {\n                " + name +
            " winFree: handle;\n            }\n        }\n    }"};
    ownedHandles_.push_back(owned);
    return name;
}

// The function under its own name, answering the owned handle, over a private import of it.
void Importer::addOwningFunction(const ImportLibrary& library, const std::string& name, const std::string& import, const std::string& parameters,
                                 const std::string& arguments, const std::string& result, const std::string& owner, const std::vector<int64_t>& invalid,
                                 bool setsLastError)
{
    auto& hidden = privateMessages_[library.name];
    const std::string className = capitalized(library.name);
    hidden.push_back(import + "win" + name + parameters + result + ";");
    if (constantNames_.insert(generalError).second) {
        constants_.push_back({generalError, std::string(" := ") + generalErrorValue});
    }
    std::string test = "winHandle <> nil";
    std::string body = "        winHandle := " + className + " win" + name + arguments + ";\n        if winHandle <> nil {\n";
    std::string made = "return " + owner + " owning: winHandle;\n";
    if (invalid.empty()) {
        body += "            " + made;
    }
    else {
        std::string valid;
        for (int64_t value : invalid) {
            valid += (valid.empty() ? "" : " and ") + std::string("winHandle value <> ") + std::to_string(static_cast<uint64_t>(value));
        }
        body += "            if " + valid + " {\n                " + made + "            }\n";
    }
    body += "        }\n";
    if (setsLastError) {
        const std::string lastError = "@[extern: \"C\", symbol: \"GetLastError\"] msg winLastError -> uint32;";
        if (std::find(hidden.begin(), hidden.end(), lastError) == hidden.end()) {
            hidden.push_back(lastError);
            // HRESULT_FROM_WIN32, so handles and COM fail with the same kind of code.
            hidden.push_back("@[static] msg winFailure -> int32 {\n            code := unsafe (" + className + " winLastError) asInt64;\n            if code = 0 {\n                return " +
                             generalError + ";\n            }\n            if code > 2147483647 {\n                return (code - 4294967296) asInt32;\n            }\n"
                             "            return ((code and 65535) - 2147024896) asInt32;\n        }");
        }
        body += "        fail " + className + " winFailure;\n    }";
    }
    else {
        body += std::string("        fail ") + generalError + ";\n    }";
    }
    messages_[library.name].push_back("@[static] unsafe msg " + functionMessages_[name] + parameters + " -> " + owner + " {\n" + body);
}

void Importer::bindFunctions()
{
    for (const ImportLibrary& library : manifest_.libraries) {
        std::string dll = lowered(library.name);
        for (const std::string& pattern : library.functions) {
            bool matched = false;
            std::string elsewhere;
            for (const auto& [name, function] : functions_) {
                if (!matchesPattern(pattern, name)) {
                    continue;
                }
                std::string module = lowered(function.dll);
                if (module.size() > 4 && module.compare(module.size() - 4, 4, ".dll") == 0) {
                    module.resize(module.size() - 4);
                }
                if (module != dll) {
                    elsewhere = "'" + name + "' is in " + function.dll;
                    continue;
                }
                matched = true;
                auto& bound = bound_functions_[library.name];
                if (std::find(bound.begin(), bound.end(), function.entry) != bound.end()) {
                    continue;
                }
                MethodDefSig signature = function.method.Signature();
                if (enum_mask(signature.CallConvention(), CallingConvention::VarArg) == CallingConvention::VarArg) {
                    result_.notes.push_back("function '" + name + "' takes a variable number of arguments, so it isn't bound: declare one binding per use, as '@[extern: \"C\", symbol: \"" + name + "\", variadic: <fixed count>]'");
                    continue;
                }
                std::vector<MethodParam> params = paramsOf(function.method, signature);
                int encoding = textEncoding(name, params);
                std::vector<std::string> types;
                std::vector<std::string> names;
                std::string why;
                bool ok = true;
                for (const MethodParam& param : params) {
                    std::string spelled;
                    ok = ok && spell(*param.sig, Spot{Use::param, param.flags, param.isConst, encoding}, spelled, why);
                    types.push_back(spelled);
                    names.push_back(param.name);
                }
                std::string resultType;
                if (ok && signature.ReturnType()) {
                    ok = spell(signature.ReturnType().Type(), Spot{Use::result}, resultType, why);
                }
                if (!ok) {
                    result_.notes.push_back("function '" + name + "': " + why);
                    continue;
                }
                std::vector<std::string> labels = parameterLabels(names);
                std::string head = messageName(name);
                for (int n = 2; !messageNames_.insert(library.name + " " + head).second; ++n) {
                    head = messageName(name) + std::to_string(n);
                }
                functionMessages_[name] = head;
                std::string parameters;
                std::string arguments;
                for (size_t i = 0; i < types.size(); ++i) {
                    parameters += i == 0 ? ": (" + labels[i] + ": " + types[i] + ")" : " " + labels[i] + ": (" + types[i] + ")";
                    arguments += (i == 0 ? ": " : " " + labels[i] + ": ") + labels[i];
                }
                std::string import = "@[extern: \"C\", symbol: \"" + function.entry + "\"" + (encoding == 16 ? ", strings: utf16" : "") + "] msg ";
                std::string result = resultType.empty() ? "" : " -> " + resultType;
                if (std::find(library.owned.begin(), library.owned.end(), name) == library.owned.end()) {
                    messages_[library.name].push_back(import + head + parameters + result + ";");
                }
                else {
                    std::vector<int64_t> invalid;
                    std::string owner = bindOwnedHandle(name, function, invalid);
                    if (owner.empty()) {
                        continue;
                    }
                    addOwningFunction(library, name, import, parameters, arguments, result, owner, invalid, function.setsLastError);
                }
                bound.push_back(function.entry);
                ++result_.functionCount;
            }
            if (!matched) {
                result_.errors.push_back("library '" + library.name + "': no function in the metadata matches '" + pattern + "'" +
                                         (elsewhere.empty() ? "" : " (" + elsewhere + ")"));
            }
        }
    }
}

void Importer::bindTypes()
{
    for (const std::string& pattern : manifest_.types) {
        bool matched = false;
        for (const auto& [name, types] : byShortName_) {
            if (!matchesPattern(pattern, name)) {
                continue;
            }
            for (const TypeDef& type : types) {
                if (is_nested(type)) {
                    continue;
                }
                matched = true;
                const Bound& bound = bind(type);
                if (bound.failed) {
                    result_.notes.push_back("type '" + name + "': " + bound.why);
                }
                else if (bound.kind == Kind::interfaceType) {
                    bindInterfaceMethods(type);
                }
            }
        }
        if (!matched) {
            result_.errors.push_back("no type in the metadata matches '" + pattern + "'");
        }
    }
}

void Importer::bindConstants()
{
    for (const std::string& pattern : manifest_.constants) {
        bool matched = false;
        for (const auto& [name, field] : apisConstants_) {
            if (!matchesPattern(pattern, name)) {
                continue;
            }
            matched = true;
            if (constantNames_.count(name) != 0) {
                continue;
            }
            auto guid = attributeArguments(field.CustomAttribute(), "GuidAttribute");
            if (!guid.empty()) {
                std::string value = guidText(guid.front());
                if (!value.empty()) {
                    bindGuid();
                    constantNames_.insert(name);
                    constants_.push_back({name, " := " + value});
                }
                continue;
            }
            bool ok = false;
            std::string value = numberText(field.Constant().Value(), ok);
            if (!ok) {
                result_.notes.push_back("constant '" + name + "' isn't a number");
                continue;
            }
            constantNames_.insert(name);
            constants_.push_back({name, " := " + value});
        }
        for (const auto& [name, value] : enumMembers_) {
            if (!matchesPattern(pattern, name)) {
                continue;
            }
            matched = true;
            if (constantNames_.insert(name).second) {
                constants_.push_back({name, " := " + value});
            }
        }
        // COM classes: the metadata has each as an empty struct with a GUID, C as `CLSID_name`.
        for (const auto& [name, types] : byShortName_) {
            std::string constant = "CLSID_" + name;
            if (!matchesPattern(pattern, constant)) {
                continue;
            }
            for (const TypeDef& type : types) {
                auto fields = type.FieldList();
                auto guid = attributeArguments(type.CustomAttribute(), "GuidAttribute");
                bool isClass = extendsName(type) == "System.ValueType" && fields.first == fields.second && !guid.empty();
                std::string value = isClass ? guidText(guid.front()) : std::string();
                if (value.empty()) {
                    continue;
                }
                matched = true;
                bindGuid();
                if (constantNames_.insert(constant).second) {
                    constants_.push_back({constant, " := " + value});
                }
            }
        }
        if (!matched) {
            result_.errors.push_back("no constant in the metadata matches '" + pattern + "'");
        }
    }
}

// The functions that free owned handles go in their DLL's import library, bound or not. What's
// left in `freeImports_` is for DLLs the manifest doesn't name.
void Importer::addFreeImports()
{
    for (const ImportLibrary& library : manifest_.libraries) {
        auto needed = freeImports_.find(lowered(library.name));
        if (needed == freeImports_.end()) {
            continue;
        }
        auto& bound = bound_functions_[library.name];
        for (const std::string& function : needed->second) {
            if (std::find(bound.begin(), bound.end(), function) == bound.end()) {
                bound.push_back(function);
            }
        }
        freeImports_.erase(needed);
    }
}

void Importer::write()
{
    result_.constantCount = static_cast<int>(constants_.size());
    std::ostringstream out;
    out << "# Generated by bobimport from " << manifestName_ << " and the Win32 metadata (design §6.9). Don't edit it: change the manifest and run bobimport again.\n";
    std::string links;
    addFreeImports();
    std::set<std::string> linked;
    for (const ImportLibrary& library : manifest_.libraries) {
        auto bound = bound_functions_.find(library.name);
        if (bound != bound_functions_.end() && !bound->second.empty() && linked.insert(library.name).second) {
            links += (links.empty() ? "" : ", ") + library.name;
        }
    }
    for (const auto& [dll, functions] : freeImports_) {
        links += (links.empty() ? "" : ", ") + dll;
    }
    if (!links.empty()) {
        out << "@[links: \"" << links << "\"] ";
    }
    out << "module " << manifest_.module << ", " << manifest_.version << "\n{\n    interface {\n";
    for (const std::string& declaration : declarations_) {
        out << "        " << declaration << "\n";
    }
    for (const auto& [name, value] : constants_) {
        out << "        @[constant] " << name << value << ";\n";
    }
    auto writeMessages = [&](const std::string& opening, const std::vector<std::string>& messages) {
        out << "        " << opening << " {\n";
        for (const std::string& message : messages) {
            std::istringstream lines(message);
            std::string line;
            while (std::getline(lines, line)) {
                // Bodies are written one level deeper than they print.
                if (line.compare(0, 4, "    ") == 0) {
                    line.erase(0, 4);
                }
                out << "            " << line << "\n";
            }
        }
        out << "        }\n";
    };
    auto addLibrary = [&](const std::string& name, const std::vector<std::string>& functions) {
        ImportedLibrary imported;
        imported.name = name;
        imported.className = capitalized(name);
        imported.functions = functions;
        imported.defText = "LIBRARY " + name + ".dll\nEXPORTS\n";
        for (const std::string& function : functions) {
            imported.defText += "    " + function + "\n";
        }
        result_.libraries.push_back(imported);
    };
    for (const ImportLibrary& library : manifest_.libraries) {
        addLibrary(library.name, bound_functions_[library.name]);
        auto messages = messages_.find(library.name);
        if (messages == messages_.end()) {
            continue;
        }
        std::vector<std::string> all;
        auto hidden = privateMessages_.find(library.name);
        if (hidden != privateMessages_.end()) {
            std::string block = "private {\n";
            for (const std::string& message : hidden->second) {
                block += "        " + message + "\n";
            }
            all.push_back(block + "    }");
        }
        all.insert(all.end(), messages->second.begin(), messages->second.end());
        writeMessages("class " + capitalized(library.name), all);
    }
    for (const auto& [dll, functions] : freeImports_) {
        addLibrary(dll, functions);
    }
    for (const auto& [name, messages] : extensions_) {
        writeMessages("extends " + name, messages);
    }
    for (const std::string& key : ownerOrder_) {
        const OwnerClass& owner = owners_.at(key);
        writeMessages("class " + owner.name + (owner.base.empty() ? "" : " inherits " + owner.base), owner.messages);
    }
    for (const OwnedHandle& owned : ownedHandles_) {
        writeMessages("class " + owned.name, owned.messages);
    }
    if (!agileMessages_.empty()) {
        writeMessages("class AgileReference", agileMessages_);
    }
    out << "    }\n";
    if (!vtables_.empty()) {
        out << "\n    # Each COM interface's function table, as the C form of its header lays it out.\n    implementation {\n";
        for (const std::string& table : vtables_) {
            out << "        " << table << "\n";
        }
        out << "    }\n";
    }
    out << "}\n";
    result_.moduleSource = out.str();
}

void Importer::run()
{
    try {
        cache_ = std::make_unique<cache>(manifest_.metadata);
    }
    catch (const std::exception& e) {
        result_.errors.push_back("can't read the metadata '" + manifest_.metadata + "': " + e.what());
        return;
    }
    const char* phase = "indexing it";
    try {
        index();
        phase = "binding functions";
        bindFunctions();
        phase = "binding types";
        bindTypes();
        phase = "binding constants";
        bindConstants();
        phase = "binding factories";
        bindFactories();
        checkAnyThread();
        write();
    }
    catch (const std::exception& e) {
        result_.errors.push_back(std::string("the metadata isn't what bobimport expects (") + phase + "): " + e.what());
    }
}

}

ImportResult importMetadata(const ImportManifest& manifest, const std::string& manifestName)
{
    ImportResult result;
    Importer importer(manifest, manifestName, result);
    importer.run();
    return result;
}

}
