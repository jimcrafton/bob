#include "codegen/natvis.h"

#include <llvm/ADT/STLExtras.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/ADT/StringExtras.h>
#include <llvm/ADT/StringSet.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Metadata.h>
#include <llvm/Transforms/Utils/ModuleUtils.h>

#include <algorithm>
#include <map>

namespace bob::codegen {

namespace {

// More fields than this in one line help nobody: expanding the value shows them all.
constexpr size_t summaryFields = 6;

std::string escaped(llvm::StringRef text)
{
    std::string result;
    for (char c : text) {
        switch (c) {
        case '<':
            result += "&lt;";
            break;
        case '>':
            result += "&gt;";
            break;
        case '&':
            result += "&amp;";
            break;
        case '"':
            result += "&quot;";
            break;
        default:
            result += c;
        }
    }
    return result;
}

// ` Condition="…"`, or nothing.
std::string conditionAttribute(const std::string& condition)
{
    return condition.empty() ? "" : " Condition=\"" + escaped(condition) + "\"";
}

std::string displayString(const std::string& text, const std::string& condition = "")
{
    return "    <DisplayString" + conditionAttribute(condition) + ">" + escaped(text) + "</DisplayString>\n";
}

std::string item(const std::string& name, const std::string& value, const std::string& condition = "")
{
    return "      <Item Name=\"" + escaped(name) + "\"" + conditionAttribute(condition) + ">" + escaped(value) + "</Item>\n";
}

std::string arrayItems(const std::string& count, const std::string& elements, const std::string& condition = "")
{
    return "      <ArrayItems" + conditionAttribute(condition) + "><Size>" + escaped(count) + "</Size><ValuePointer>" + escaped(elements) +
           "</ValuePointer></ArrayItems>\n";
}

std::string expand(const std::string& items)
{
    return "    <Expand>\n" + items + "    </Expand>\n";
}

std::string typeElement(const std::string& name, const std::string& body)
{
    return "  <Type Name=\"" + escaped(name) + "\">\n" + body + "  </Type>\n";
}

// A class's entry starts with this; its fields are one to a line, and lists are separated by spaces.
constexpr const char* classEntry = "class";

// dbgeng evaluates the conditions of an entry's ExpandedItems for every object it lists, open or not: about 0.1 ms each. A
// type with more of them than this has them behind an item, which it leaves alone until it's opened.
constexpr size_t inlineConditions = 16;

std::string objectElement(const detail::Natvis::Class& type, const std::vector<detail::Natvis::Class>& defined)
{
    auto fieldsOf = [](const std::string& key, const std::string& attributes) {
        return "      <ExpandedItem" + attributes + ">*(" + key + "__fields*)this</ExpandedItem>\n";
    };
    std::string declared;
    for (const std::string& key : type.fields) {
        declared += fieldsOf(key, "");
    }
    // What a subclass adds, when the object is exactly that. The declared fields are there whatever it is, so an object
    // of a class this image doesn't have still shows those. Optional: the linker drops a class nothing uses.
    std::string added;
    size_t conditions = 0;
    for (const detail::Natvis::Class& other : defined) {
        if (!llvm::is_contained(other.ancestors, type.key)) {
            continue;
        }
        for (const std::string& key : other.fields) {
            if (!llvm::is_contained(type.fields, key)) {
                added += fieldsOf(key, conditionAttribute("isa == &class_" + other.key) + " Optional=\"true\"");
                ++conditions;
            }
        }
    }
    const std::string header = item("[refs]", "refs,d") + item("[class]", "*isa");
    const std::string name = displayString("{*isa}");
    if (conditions <= inlineConditions) {
        return typeElement(type.type, name + expand(declared + added + header));
    }
    return typeElement(type.type, name + expand(declared + item("[object]", "*(" + type.key + "__object*)this") + header)) +
           typeElement(type.key + "__object", name + expand(declared + added + header));
}

}

std::string natvisDocument(const std::vector<std::string>& entries)
{
    std::string elements;
    std::vector<detail::Natvis::Class> classes;
    std::map<std::string, size_t> indices;
    for (const std::string& entry : entries) {
        llvm::SmallVector<llvm::StringRef> lines;
        llvm::StringRef(entry).split(lines, '\n');
        if (lines[0] != classEntry || lines.size() != 7) {
            elements += entry;
            continue;
        }
        detail::Natvis::Class read{lines[1].str(), lines[2].str(), lines[3] == "1", lines[4] == "1"};
        for (auto [text, list] : {std::pair(lines[5], &read.fields), std::pair(lines[6], &read.ancestors)}) {
            llvm::SmallVector<llvm::StringRef> keys;
            text.split(keys, ' ', -1, false);
            for (llvm::StringRef key : keys) {
                list->push_back(key.str());
            }
        }
        // Units that import a class describe it too.
        auto [at, isNew] = indices.insert({read.key, classes.size()});
        if (isNew) {
            classes.push_back(std::move(read));
        }
        else if (read.isDefined) {
            classes[at->second] = std::move(read);
        }
    }
    std::vector<detail::Natvis::Class> defined;
    llvm::copy_if(classes, std::back_inserter(defined), [](const detail::Natvis::Class& type) { return type.isDefined; });
    for (const detail::Natvis::Class& type : classes) {
        elements += objectElement(type, defined);
    }
    if (!classes.empty()) {
        std::string names;
        for (const detail::Natvis::Class& type : defined) {
            if (type.isNameless) {
                names += "    <DisplayString Condition=\"this == &amp;class_" + type.key + "\" Optional=\"true\">" + type.type + "</DisplayString>\n";
            }
        }
        elements += typeElement("classInfo", names + displayString("{name->bytes,[name->byteCount]s8b}", "name != 0") + displayString("(no name)"));
    }
    return "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
           "<AutoVisualizer xmlns=\"http://schemas.microsoft.com/vstudio/debugger/natvis/2010\">\n" +
           elements + "</AutoVisualizer>\n";
}

namespace detail {

void Natvis::add(const std::string& name, const std::string& body)
{
    bool isReadable = !name.empty() && std::all_of(name.begin(), name.end(), [](char c) { return llvm::isAlnum(c) || llvm::StringRef("_.<>()[]*, ").contains(c); });
    std::string entry = typeElement(name, body);
    if (isReadable && seen_.insert(entry).second) {
        entries_.push_back(std::move(entry));
    }
}

void Natvis::record(const std::string& name, const std::vector<Part>& fields)
{
    std::string text;
    size_t shown = 0;
    for (const Part& field : fields) {
        if (shown == summaryFields) {
            text += ", ...";
            break;
        }
        text += (text.empty() ? "" : ", ") + (field.name.empty() ? "" : field.name + " = ") + (field.value.empty() ? "?" : "{" + field.value + "}");
        ++shown;
    }
    add(name, displayString("(" + text + ")"));
}

void Natvis::payloadEnum(const std::string& name, const std::vector<Case>& cases)
{
    std::string shown;
    std::string items;
    for (const Case& one : cases) {
        std::string condition = "tag == " + std::to_string(one.tag);
        shown += displayString(one.name + (!one.hasPayload ? "" : one.value.empty() ? ": ?" : ": {" + one.value + "}"), condition);
        if (!one.value.empty()) {
            items += item(one.name, one.value, condition);
        }
    }
    add(name, shown + (items.empty() ? "" : expand(items)));
}

void Natvis::string()
{
    // `s8b` in our own quotes: with `s8`, dbgeng loses the closing one after text that isn't ASCII.
    const std::string isInline = "inlineInfo >= 128";
    const std::string isBuffer = "inlineInfo < 128";
    auto bytes = [](const std::string& count, const std::string& start, const std::string& condition) {
        return "      <Synthetic Name=\"[bytes]\"" + conditionAttribute(condition) + ">\n" + displayString("{{count = {" + count + ",d}}}") +
               expand(arrayItems(count, "(unsigned char*)" + start)) + "      </Synthetic>\n";
    };
    add("string", displayString("\"\"", "info == 0 || inlineInfo == 128") + displayString("\"{inlineBytes,[inlineInfo & 127]s8b}\"", isInline) +
                      displayString("\"{buffer->bytes,[info]s8b}\"") +
                      expand(item("[count]", "inlineInfo & 127,d", isInline) + item("[count]", "info,d", isBuffer) +
                             bytes("inlineInfo & 127", "inlineBytes", "inlineInfo > 128") +
                             bytes("info", "buffer->bytes", isBuffer + " && info != 0")));
}

void Natvis::array()
{
    // An empty one can have no storage.
    const std::string stored = "storage != 0";
    add("array<*>", displayString("{{count = {storage->count,d}}}", stored) + displayString("{{count = 0}}") +
                        expand(item("[capacity]", "storage->capacity,d", stored) + arrayItems("storage->count", "storage->elements", stored)));
}

void Natvis::slice()
{
    add("slice<*>", displayString("{{count = {count,d}}}") + expand(arrayItems("count", "data")));
}

void Natvis::optional()
{
    add("optional<*>", displayString("{value}", "hasValue") + displayString("nil") + expand(item("value", "value", "hasValue")));
}

void Natvis::block()
{
    add("block<*>", displayString("{code}") + expand(item("[environment]", "environment")));
}

void Natvis::table(const std::string& kind, bool hasValues)
{
    // A slot's hash is 0 when it was never used and 1 when its entry was removed (src/runtime/core/tables.cpp).
    const std::string slot = "storage->entries->items[i]";
    add(kind + "<*>", displayString("{{count = {storage->count,d}}}", "storage != 0") + displayString("{{count = 0}}") +
                          expand("      <CustomListItems Condition=\"storage != 0\">\n"
                                 "        <Variable Name=\"i\" InitialValue=\"0\"/>\n"
                                 "        <Size>storage-&gt;count</Size>\n"
                                 "        <Loop>\n"
                                 "          <Break Condition=\"i &gt;= storage-&gt;capacity\"/>\n"
                                 "          <Item Condition=\"" + escaped(slot + ".hash > 1") + "\">" + escaped(slot + (hasValues ? "" : ".key")) + "</Item>\n"
                                 "          <Exec>i++</Exec>\n"
                                 "        </Loop>\n"
                                 "      </CustomListItems>\n"));
    if (hasValues) {
        add("tableEntry<*>", displayString("{key} = {value}") + expand(item("key", "key") + item("value", "value")));
    }
}

void Natvis::object(const Class& described)
{
    std::string entry = llvm::join(std::vector<std::string>{classEntry, described.type, described.key, described.isDefined ? "1" : "0",
                                                            described.isNameless ? "1" : "0", llvm::join(described.fields, " "),
                                                            llvm::join(described.ancestors, " ")},
                                   "\n");
    if (seen_.insert(entry).second) {
        entries_.push_back(std::move(entry));
    }
}

void Natvis::emit(llvm::Module& module) const
{
    if (entries_.empty()) {
        return;
    }
    // Each entry ends with a NUL.
    std::string text;
    for (const std::string& entry : entries_) {
        text += entry;
        text += '\0';
    }
    llvm::Constant* bytes = llvm::ConstantDataArray::getString(module.getContext(), text, false);
    auto* global = new llvm::GlobalVariable(module, bytes->getType(), true, llvm::GlobalValue::PrivateLinkage, bytes, "natvis");
    global->setSection(natvisSection);
    global->setAlignment(llvm::Align(1));
    global->setMetadata(llvm::LLVMContext::MD_exclude, llvm::MDNode::get(module.getContext(), {}));
    llvm::appendToCompilerUsed(module, {global});
}

}

}
