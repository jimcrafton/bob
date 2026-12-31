// `Target`: what the program is built for (docs/semantics.md "Target"). Every message is a constant, so compile-time
// code, which runs in bobc, still gets the program's answers.

#include "analyzerInternal.h"

#include <iterator>

namespace bob::sema::detail {

namespace {

enum class Os : uint8_t { windows, linux_, macos, none };
enum class Architecture : uint8_t { x64, arm64 };
enum class ProgramProfile : uint8_t { hosted, freestanding, uefi };

// Only what this bobc can build for: a port adds its names (TD2, docs/design.md §13).
constexpr const char* osNames[] = {"windows", "linux", "macos", "none"};
constexpr const char* architectureNames[] = {"x64", "arm64"};
constexpr const char* profileNames[] = {"hosted", "freestanding", "uefi"};

Os osOf(TargetSystem system)
{
    return system == TargetSystem::windows ? Os::windows : system == TargetSystem::macos ? Os::macos : Os::linux_;
}

}

EnumInfo* Analyzer::targetEnum(const std::string& name)
{
    if (name == "TargetOs") {
        if (model_.targetOsEnum == nullptr) {
            model_.targetOsEnum = builtinEnum("TargetOs", osNames, std::size(osNames));
        }
        return model_.targetOsEnum;
    }
    if (name == "TargetArchitecture") {
        if (model_.targetArchitectureEnum == nullptr) {
            model_.targetArchitectureEnum = builtinEnum("TargetArchitecture", architectureNames, std::size(architectureNames));
        }
        return model_.targetArchitectureEnum;
    }
    if (name == "TargetProfile") {
        if (model_.targetProfileEnum == nullptr) {
            model_.targetProfileEnum = builtinEnum("TargetProfile", profileNames, std::size(profileNames));
        }
        return model_.targetProfileEnum;
    }
    return nullptr;
}

std::optional<Analyzer::TypeConstant> Analyzer::targetAnswer(const std::string& selector)
{
    const BuiltinMessage* message = builtinMessage(types_.target(), true, selector);
    if (message == nullptr) {
        return std::nullopt;
    }
    const TargetSystem system = options_.target.value_or(TargetSystem::windows);
    const Os os = options_.freestanding ? Os::none : osOf(system);
    const bool isWindows = system == TargetSystem::windows;
    const std::string answer = resultType(*message, types_.target());
    const EnumInfo* names = targetEnum(answer);
    const Type* type = names != nullptr ? names->type : types_.builtin(answer);
    const auto value = [&]() -> int64_t {
        if (selector == "os") {
            return static_cast<int64_t>(os);
        }
        if (selector == "architecture") {
            return static_cast<int64_t>(isX64(system) ? Architecture::x64 : Architecture::arm64);
        }
        if (selector == "profile") {
            return static_cast<int64_t>(!options_.freestanding ? ProgramProfile::hosted : options_.uefi ? ProgramProfile::uefi : ProgramProfile::freestanding);
        }
        if (selector == "isUnix") {
            return os == Os::linux_ || os == Os::macos;
        }
        if (selector == "isApple") {
            return os == Os::macos;
        }
        if (selector == "pointerSize") {
            return 8;
        }
        if (selector == "cacheLineSize") {
            return system == TargetSystem::macos ? 128 : 64;
        }
        if (selector == "vectorSize") {
            return options_.processor.vectorSize;
        }
        if (selector == "cLongSize") {
            return isWindows ? 4 : 8;
        }
        if (selector == "wideCharSize") {
            return isWindows ? 2 : 4;
        }
        // True for every target so far; Linux on arm64 has an unsigned `char`.
        if (selector == "isLittleEndian" || selector == "isCCharSigned") {
            return 1;
        }
        return options_.processor.features.count(selector) != 0;
    };
    return TypeConstant{type, value()};
}

const Type* Analyzer::checkTargetSend(const Node* send, const Type* receiver, const std::string& selector, const std::vector<Node*>& arguments,
                                      SourceRange selectorRange)
{
    if (receiver->kind != TypeKind::meta || receiver->instance != types_.target()) {
        return nullptr;
    }
    const std::optional<TypeConstant> answer = targetAnswer(selector);
    if (!answer) {
        for (const Node* argument : arguments) {
            check(argument, nullptr);
        }
        reportUnknownTargetMessage(selector, selectorRange);
        return types_.error();
    }
    addSend(send, SendKind::constant, selector, receiver, answer->type);
    model_.sends[send->id].constant = static_cast<uint64_t>(answer->value);
    return answer->type;
}

void Analyzer::reportUnknownTargetMessage(const std::string& selector, SourceRange range)
{
    // The features or the rest: together they're too many to read.
    const bool isFeature = selector.starts_with("has");
    std::string list;
    for (const BuiltinMessage* message : builtinMessagesOf(types_.target(), true)) {
        const std::string name = message->selector;
        if (name.starts_with("has") == isFeature) {
            list += (list.empty() ? "" : ", ") + name;
        }
    }
    error(range, "sema.unknownMessage",
          "'Target' doesn't understand '" + selector + "'; " +
              (isFeature ? "the processor features are " + list : "it understands " + list + ", and processor features such as hasAvx2"));
}

}
