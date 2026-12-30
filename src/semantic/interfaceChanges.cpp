// Compares two versions of a bob DLL's interface (semantics.md, "bob DLLs", "New versions"):
// what a program built with the first can't cope with when it loads the second.

#include "analyzer.h"
#include "analyzerInternal.h"
#include "layout.h"

#include <algorithm>
#include <set>
#include <sstream>

namespace bob::sema {

namespace {

using namespace detail;

struct Version {
    parser::ParsedUnit parsed;
    SemanticModel model;
    const ModuleInfo* module = nullptr;
    // Class name -> its field and message layouts, as the DLL's symbols say.
    std::map<std::string, std::pair<std::string, std::string>> layouts;
};

std::unique_ptr<Version> load(const std::string& name, const std::string& text, AnalyzeOptions options)
{
    auto version = std::make_unique<Version>();
    DiagnosticEngine ignored;
    version->parsed = parser::parseSource("program bobCompare, 1.0.0\nimport " + name + ";\n{\n}\n", ignored);
    if (version->parsed.unit == nullptr) {
        return nullptr;
    }
    options.interfaces = {{name, {name + ".bobi", text, ""}}};
    options.source = nullptr;
    options.compilerId.clear();
    analyze(version->parsed.unit, version->model, ignored, options);
    version->module = version->model.moduleNamed(name);
    if (version->module == nullptr) {
        return nullptr;
    }
    std::stringstream entries(stringAttribute(version->module->parsed->unit, "layouts"));
    for (std::string entry; std::getline(entries, entry, ';');) {
        const size_t equals = entry.find('=');
        const size_t space = entry.find(' ', equals);
        if (space != std::string::npos) {
            version->layouts[entry.substr(0, equals)] = {entry.substr(equals + 1, space - equals - 1), entry.substr(space + 1)};
        }
    }
    return version;
}

std::set<std::string> parts(const std::string& text, char separator)
{
    std::set<std::string> all;
    std::stringstream stream(text);
    for (std::string part; std::getline(stream, part, separator);) {
        all.insert(part);
    }
    return all;
}

std::string listed(const std::vector<std::string>& names)
{
    std::string text;
    for (const std::string& name : names) {
        text += (text.empty() ? "'" : ", '") + name + "'";
    }
    return text;
}

class Comparison {
public:
    Comparison(const Version& before, const Version& after) : before_(before), after_(after) {}

    std::vector<std::string> run()
    {
        compareDeclared(before_.model.records, after_.model.records);
        compareDeclared(before_.model.enums, after_.model.enums);
        compareDeclared(before_.model.namedTypes, after_.model.namedTypes);
        compareConstants();
        for (const auto& info : before_.model.classes) {
            if (info->origin.module == before_.module) {
                compareClass(*info);
            }
        }
        for (const auto& info : after_.model.classes) {
            if (info->origin.module == after_.module && !info->isProtocol && classIn(before_, *info) == nullptr) {
                checkNewClass(*info);
            }
        }
        for (const MessageInfo* message : before_.module->program.messages) {
            const auto& now = after_.module->program.bySelector;
            auto found = now.find(message->selector);
            compareMessage("'" + before_.module->name + " " + message->selector + "'", message, found != now.end() ? found->second : nullptr, false);
        }
        compareExtensions();
        return std::move(changes_);
    }

private:
    void report(const std::string& change) { changes_.push_back(change); }

    static std::string nameOf(const Origin& origin, const std::string& name) { return origin.space.empty() ? name : origin.space + "." + name; }

    static std::string declaration(const ast::Node* decl, const ModuleInfo* module)
    {
        return decl != nullptr ? module->text.substr(decl->range.begin, decl->range.end - decl->range.begin) : "";
    }

    static uint64_t size(const Type* type) { return type != nullptr && type->kind != TypeKind::error ? sizeOf(type) : 0; }

    // Records, enums and named types: importers have their values and layouts compiled in.
    template <typename Info>
    void compareDeclared(const std::vector<std::unique_ptr<Info>>& before, const std::vector<std::unique_ptr<Info>>& after)
    {
        for (const auto& old : before) {
            if (old->origin.module != before_.module) {
                continue;
            }
            const std::string name = nameOf(old->origin, old->name);
            auto now = std::find_if(after.begin(), after.end(), [&](const auto& each) { return each->origin.module == after_.module && nameOf(each->origin, each->name) == name; });
            if (now == after.end()) {
                report("'" + name + "' is gone");
            }
            else if (declaration(old->decl, before_.module) != declaration((*now)->decl, after_.module) || size(old->type) != size((*now)->type) || attributes(old->decl) != attributes((*now)->decl)) {
                report("'" + name + "' is declared otherwise");
            }
        }
    }

    static std::set<std::string> attributes(const ast::Node* decl)
    {
        std::set<std::string> all;
        for (const ast::Attribute* attribute : decl != nullptr ? decl->attributes : std::vector<ast::Attribute*>()) {
            auto number = ast::nodeCast<ast::IntegerLiteral>(attribute->value);
            all.insert(attribute->name + (number != nullptr ? " " + number->text : ""));
        }
        return all;
    }

    // Importers keep the value they were built with; only its type matters.
    void compareConstants()
    {
        for (const auto& old : before_.model.constants) {
            if (old->origin.module != before_.module) {
                continue;
            }
            const std::string name = nameOf(old->origin, old->name);
            const auto& all = after_.model.constants;
            auto now = std::find_if(all.begin(), all.end(), [&](const auto& each) { return each->origin.module == after_.module && nameOf(each->origin, each->name) == name; });
            if (now == all.end()) {
                report("the constant '" + name + "' is gone");
            }
            else if (typeName(old->type) != typeName((*now)->type)) {
                report("the constant '" + name + "' is a '" + typeName((*now)->type) + "', not a '" + typeName(old->type) + "'");
            }
        }
    }

    void compareExtensions()
    {
        for (const auto& extension : before_.model.extensions) {
            for (const MessageInfo* message : extension->messageList) {
                if (message->origin.module != before_.module) {
                    continue;
                }
                const MessageInfo* now = nullptr;
                for (const auto& each : after_.model.extensions) {
                    for (const MessageInfo* other : each->messageList) {
                        if (other->origin.module == after_.module && typeName(each->type) == typeName(extension->type) && other->selector == message->selector &&
                            other->isInstance == message->isInstance) {
                            now = other;
                        }
                    }
                }
                compareMessage("'" + typeName(extension->type) + " " + message->selector + "'", message, now, false);
            }
        }
    }

    static const ClassInfo* classIn(const Version& version, const ClassInfo& info)
    {
        for (const auto& each : version.model.classes) {
            if (each->origin.module == version.module && each->unitName == info.unitName && each->name == info.name) {
                return each.get();
            }
        }
        return nullptr;
    }

    static std::string superclassOf(const ClassInfo& info)
    {
        return info.superclass != nullptr ? info.superclass->unitName + "." + info.superclass->name : "";
    }

    static std::set<std::string> protocolsOf(const ClassInfo& info)
    {
        std::set<std::string> names;
        for (const ClassInfo* protocol : info.isProtocol ? std::vector<const ClassInfo*>(info.protocols.begin(), info.protocols.end()) : info.conformedProtocols()) {
            names.insert(protocol->unitName + "." + protocol->name);
        }
        return names;
    }

    void compareClass(const ClassInfo& old)
    {
        const std::string name = nameOf(old.origin, old.name);
        const ClassInfo* now = classIn(after_, old);
        if (now == nullptr || now->isProtocol != old.isProtocol) {
            report("'" + name + "' is gone");
            return;
        }
        if (superclassOf(old) != superclassOf(*now)) {
            report("'" + name + "' has another superclass");
            return;
        }
        if (old.isShareable != now->isShareable || old.extensionsInside != now->extensionsInside || old.isSynchronized != now->isSynchronized) {
            report("'" + name + "' takes turns otherwise ('@[shareable]')");
        }
        if ((old.executor != nullptr ? old.executor->symbolName : "") != (now->executor != nullptr ? now->executor->symbolName : "")) {
            report("'" + name + (now->executor != nullptr ? "' runs on '" + now->executor->name + "' now" : "' isn't '@[runsOn:]' anymore"));
            return;
        }
        if (old.isOpen != now->isOpen) {
            report("'" + name + (now->isOpen ? "' is '@[open]' now, and programs were built knowing every subclass" : "' isn't '@[open]' anymore"));
        }
        if (now->reflectLevel < old.reflectLevel) {
            report("'" + name + "' has less reflection ('" + reflectLevelName(now->reflectLevel) + "')");
        }
        if (!old.isAbstract() && now->isAbstract()) {
            report("'" + name + "' is abstract now");
        }
        if ((old.destroyMessage != nullptr) != (now->destroyMessage != nullptr)) {
            report("'" + name + "' " + (now->destroyMessage != nullptr ? "has a 'destroy' now, so it can't be copied" : "has no 'destroy' anymore"));
        }
        const std::set<std::string> protocols = protocolsOf(old);
        const std::set<std::string> protocolsNow = protocolsOf(*now);
        for (const std::string& protocol : protocols) {
            if (protocolsNow.count(protocol) == 0) {
                report("'" + name + "' doesn't implement '" + protocol + "' anymore");
            }
        }
        for (const std::string& protocol : protocolsNow) {
            if (protocols.count(protocol) == 0 && (old.isOpen || old.isProtocol)) {
                report("'" + name + "' implements '" + protocol + "' now, which the subclasses programs have don't");
            }
        }
        compareLayouts(name, old, *now);
        compareClassUses(name, old, *now);
        if (old.openBelow == nullptr && !old.hidden.any && now->hidden.any && !old.isProtocol) {
            report("'" + name + "' has a private subclass now, which a 'case' over its subclasses doesn't expect");
        }
        std::set<std::pair<bool, std::string>> seen;
        for (const ClassInfo* info = &old; info != nullptr; info = info->superclass) {
            for (const std::vector<MessageInfo*>* messages : {&info->methodList, &info->classMethodList}) {
                for (const MessageInfo* message : *messages) {
                    if (seen.insert({message->isInstance, message->selector}).second) {
                        compareInClass(name, old, *now, message);
                    }
                }
            }
        }
    }

    void compareLayouts(const std::string& name, const ClassInfo& old, const ClassInfo& now)
    {
        const std::string key = old.unitName + "." + old.name;
        auto was = before_.layouts.find(key);
        auto is = after_.layouts.find(key);
        if (was == before_.layouts.end() || is == after_.layouts.end()) {
            return;
        }
        if (!old.isProtocol && was->second.first != is->second.first) {
            std::vector<std::string> added;
            std::vector<std::string> removed;
            for (const FieldInfo& field : now.fields) {
                if (old.field(field.name) == nullptr) {
                    added.push_back(field.name);
                }
            }
            for (const FieldInfo& field : old.fields) {
                if (now.field(field.name) == nullptr) {
                    removed.push_back(field.name);
                }
            }
            if (!onlyInherited(old, now, added, removed, true)) {
                report("'" + name + "' lays out its fields otherwise" + differences(added, removed));
            }
        }
        // Only what inherits or implements it has its messages' slots compiled in.
        if ((old.isProtocol || old.isOpen) && was->second.second != is->second.second) {
            std::vector<std::string> added = missingFrom(now, old);
            std::vector<std::string> removed = missingFrom(old, now);
            if (!onlyInherited(old, now, added, removed, false)) {
                report("'" + name + "', which programs can " + (old.isProtocol ? "implement" : "inherit") + ", has other messages" + differences(added, removed));
            }
        }
    }

    // Its superclass has the same changes, which are reported there.
    bool onlyInherited(const ClassInfo& old, const ClassInfo& now, const std::vector<std::string>& added, const std::vector<std::string>& removed, bool ofFields) const
    {
        const ClassInfo* above = old.superclass != nullptr ? classIn(before_, *old.superclass) : nullptr;
        const ClassInfo* aboveNow = now.superclass != nullptr ? classIn(after_, *now.superclass) : nullptr;
        if (above == nullptr || aboveNow == nullptr || (!ofFields && !above->isOpen)) {
            return false;
        }
        const std::string key = above->unitName + "." + above->name;
        auto was = before_.layouts.find(key);
        auto is = after_.layouts.find(key);
        const bool isSame = was == before_.layouts.end() || is == after_.layouts.end() ||
                            (ofFields ? was->second.first == is->second.first : was->second.second == is->second.second);
        const auto in = [&](const ClassInfo& info, const std::string& name) {
            return ofFields ? info.field(name) != nullptr : info.slotOf(name) >= 0 || info.classSlotOf(name) >= 0;
        };
        return !isSame && std::all_of(added.begin(), added.end(), [&](const std::string& name) { return in(*aboveNow, name); }) &&
               std::all_of(removed.begin(), removed.end(), [&](const std::string& name) { return in(*above, name); });
    }

    static std::string differences(const std::vector<std::string>& added, const std::vector<std::string>& removed)
    {
        std::string text = added.empty() ? "" : " (new: " + listed(added);
        if (!removed.empty()) {
            text += (text.empty() ? " (gone: " : "; gone: ") + listed(removed);
        }
        return text.empty() ? text : text + ")";
    }

    // The selectors `info` has slots for and `other` doesn't.
    static std::vector<std::string> missingFrom(const ClassInfo& info, const ClassInfo& other)
    {
        const std::vector<std::string> slots = info.isProtocol ? info.witnessSelectors() : info.slotSelectors;
        const std::vector<std::string> others = other.isProtocol ? other.witnessSelectors() : other.slotSelectors;
        std::vector<std::string> missing;
        for (const std::string& selector : slots) {
            if (std::find(others.begin(), others.end(), selector) == others.end()) {
                missing.push_back(selector);
            }
        }
        for (const std::string& selector : info.classSlots) {
            if (other.classSlotOf(selector) < 0) {
                missing.push_back(selector);
            }
        }
        return missing;
    }

    // What can't be sent to a `Class of:` it, or inherited to construct one.
    void compareClassUses(const std::string& name, const ClassInfo& old, const ClassInfo& now)
    {
        std::set<std::string> refused;
        for (const auto& [selector, missing] : now.unbuildable) {
            if (old.unbuildable.count(selector) == 0 && old.lookupClassSide(selector) != nullptr) {
                refused.insert(selector);
            }
        }
        for (const auto& [selector, refusal] : now.hidden.refused) {
            if (old.hidden.refused.count(selector) == 0 && old.hidden.refused.count("*") == 0) {
                refused.insert(selector);
            }
        }
        for (const std::string& selector : refused) {
            report(selector == "*" ? "a constructor message can't be sent to every 'Class of: " + name + "' now" : "'" + name + " " + selector + "' can't construct every subclass now");
        }
    }

    static const MessageInfo* find(const ClassInfo& info, const MessageInfo* message)
    {
        return message->isInstance ? info.lookup(message->selector) : info.lookupClassSide(message->selector);
    }

    static bool declares(const ClassInfo& info, const MessageInfo* message) { return info.sideOf(message).count(message->selector) != 0; }

    void compareInClass(const std::string& name, const ClassInfo& old, const ClassInfo& now, const MessageInfo* message)
    {
        const MessageInfo* other = find(now, message);
        if (message->isCopy || (message->isPrivate && old.openBelow == nullptr) || (!declares(old, message) && other != nullptr && !declares(now, message))) {
            return;   // an inherited one is its superclass's to report
        }
        const std::string what = "'" + name + " " + message->selector + "'";
        if (declares(old, message) && other != nullptr && !declares(now, message)) {
            report(what + " is gone: '" + name + "' inherits it now");
            return;
        }
        if (declares(old, message) || other != nullptr) {
            compareMessage(what, message, other, old.isOpen || old.isProtocol);
        }
    }

    // `canInherit`: programs can have overrides or implementations of it.
    void compareMessage(const std::string& what, const MessageInfo* old, const MessageInfo* now, bool canInherit)
    {
        if (now == nullptr) {
            report(what + " is gone");
            return;
        }
        if (typeName(old->failureType) != typeName(now->failureType)) {
            report(what + (now->failureType != nullptr ? " can fail with a '" + typeName(now->failureType) + "' now" : " can't fail anymore"));
            return;
        }
        if ((old->executor != nullptr ? old->executor->symbolName : "") != (now->executor != nullptr ? now->executor->symbolName : "")) {
            report(what + (now->executor != nullptr ? " runs on '" + now->executor->name + "' now" : " isn't '@[runsOn:]' anymore"));
            return;
        }
        if (calledAs(old) != calledAs(now) || old->compileTimeOnly != now->compileTimeOnly || old->isMutating != now->isMutating || (old->self == nullptr) != (now->self == nullptr)) {
            report(what + " takes or answers other types");
            return;
        }
        if (!old->isPrivate && now->isPrivate) {
            report(what + " is private now");
        }
        if (old->noalloc && !now->noalloc) {
            report(what + " isn't '@[noalloc]' anymore");
        }
        if (old->isOpen != now->isOpen) {
            report(what + (now->isOpen ? " is '@[open]' now, and programs were built knowing what it runs" : " isn't '@[open]' anymore"));
        }
        // What's assumed of an open message anyway.
        if (!old->isOpen) {
            compareKept(what, old, now);
        }
        if (!canInherit) {
            return;
        }
        for (const char* contract : {"contract", "contractFrame"}) {
            if (attributeText(old, contract) != attributeText(now, contract)) {
                report(what + " has another contract, which overrides and implementations in programs run");
                break;
            }
        }
        const std::set<std::string> uses = parts(attributeText(old, "receiver"), ';');
        for (const std::string& use : parts(attributeText(now, "receiver"), ';')) {
            if (uses.count(use) == 0) {
                report(what + " does more with the class it's sent to, which may not work for subclasses in programs");
                break;
            }
        }
    }

    void compareKept(const std::string& what, const MessageInfo* old, const MessageInfo* now)
    {
        if (now->selfEscapes && !old->selfEscapes) {
            report(what + " may keep its receiver now, which programs may have put on the stack");
        }
        for (size_t i = 0; i < now->paramEscapes.size() && i < now->params.size(); ++i) {
            if (now->paramEscapes[i] && !(i < old->paramEscapes.size() && old->paramEscapes[i])) {
                report(what + " may keep '" + now->params[i]->name + "' now, which programs may have put on the stack");
            }
        }
    }

    static std::string attributeText(const MessageInfo* message, const char* name) { return message->decl != nullptr ? stringAttribute(message->decl, name) : ""; }

    // Programs get its objects as its superclass's, so it must do no more than they expect of that.
    void checkNewClass(const ClassInfo& info)
    {
        const ClassInfo* above = info.superclass;
        const ClassInfo* old = nullptr;
        while (above != nullptr && old == nullptr) {
            old = above->origin.module == after_.module ? classIn(before_, *above) : nullptr;
            above = above->superclass;
        }
        if (old == nullptr) {
            return;
        }
        const std::string name = nameOf(info.origin, info.name);
        if (old->openBelow == nullptr && !old->hidden.any) {
            report("'" + name + "' is a new subclass of '" + nameOf(old->origin, old->name) + "', which a 'case' over its subclasses doesn't expect");
        }
        for (const std::vector<MessageInfo*>* messages : {&info.methodList, &info.classMethodList}) {
            for (const MessageInfo* message : *messages) {
                const MessageInfo* inherited = find(*old, message);
                if (inherited != nullptr && !message->isCopy && !inherited->isOpen && !inherited->isPrivate) {
                    compareKept("'" + name + " " + message->selector + "'", inherited, message);
                }
            }
        }
    }

    const Version& before_;
    const Version& after_;
    std::vector<std::string> changes_;
};

}

std::optional<std::vector<std::string>> breakingChanges(const std::string& name, const std::string& before, const std::string& after, const AnalyzeOptions& options)
{
    const std::unique_ptr<Version> old = load(name, before, options);
    const std::unique_ptr<Version> now = load(name, after, options);
    if (old == nullptr || now == nullptr) {
        return std::nullopt;
    }
    return Comparison(*old, *now).run();
}

}
