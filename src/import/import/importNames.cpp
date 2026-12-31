#include "import/importNames.h"

#include "lexer/lexer.h"

#include <cctype>
#include <map>
#include <set>

namespace bob::import {

std::string grouped(const std::string& type)
{
    // Brackets only group a type message used as an argument (design §3.6, D7).
    bool typeMessage = type.find(": ") != std::string::npos && type.front() != '{' && type.front() != '[' && type.rfind("cFunction", 0) != 0;
    return typeMessage ? "[" + type + "]" : type;
}

bool startsUpper(const std::string& name)
{
    return !name.empty() && std::isupper(static_cast<unsigned char>(name[0])) != 0;
}

std::string capitalized(std::string name)
{
    if (!name.empty()) {
        name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
    }
    return name;
}

std::string lowerFirst(std::string name)
{
    if (!name.empty()) {
        name[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(name[0])));
    }
    return name;
}

std::string bobName(std::string name, size_t index)
{
    static const std::set<std::string> receivers = {"self", "super"};
    while (!name.empty() && name.front() == '_') {
        name.erase(name.begin());
    }
    if (name.empty()) {
        return "arg" + std::to_string(index);
    }
    if (std::isdigit(static_cast<unsigned char>(name.front())) != 0) {
        return "m" + name;
    }
    name = lowerFirst(name);
    if (lexer::isReservedWord(name) || receivers.count(name) != 0) {
        name += "Value";
    }
    return name;
}

std::string lowerWord(std::string name)
{
    // The leading run of capitals and digits, less the letter that starts the next word: SHCreate, D2D1Create.
    size_t end = 0;
    while (end < name.size() && (std::isupper(static_cast<unsigned char>(name[end])) != 0 || (end > 0 && std::isdigit(static_cast<unsigned char>(name[end])) != 0))) {
        ++end;
    }
    bool nextWord = end > 1 && end < name.size() && std::islower(static_cast<unsigned char>(name[end])) != 0 &&
                    std::isupper(static_cast<unsigned char>(name[end - 1])) != 0;
    if (nextWord) {
        --end;
    }
    for (size_t i = 0; i < end; ++i) {
        name[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(name[i])));
    }
    return name;
}

std::string messageName(const std::string& cName)
{
    // Messages every object has, or that bobimport writes itself.
    static const std::set<std::string> taken = {"value", "meta", "printString", "address", "iid", "class", "copy", "raw", "init", "destroy"};
    size_t start = cName.find_first_not_of('_');
    std::string name = bobName(lowerWord(start == std::string::npos ? cName : cName.substr(start)), 0);
    return taken.count(name) != 0 ? name + "Method" : name;
}

std::string withoutPrefix(const std::string& name)
{
    static const std::set<std::string> prefixes = {
        "b",   "bstr", "cb",   "cch",  "dw",   "f",   "h",    "i",    "l",    "lp",   "lpb",   "lpc",   "lpcb",  "lpcch", "lpcw", "lpdw", "lpfn", "lpp",
        "lpsz", "lpv", "lpwsz", "n",   "p",    "pb",  "pbstr", "pc",  "pcb",  "pcch", "pch",   "pdw",   "pf",    "pfn",   "ph",   "pi",   "pl",   "pn",
        "pp",  "ppb",  "ppsz", "ppv",  "ppwsz", "psz", "pu",  "pul",  "pull", "pv",   "pw",    "pwsz",  "pwz",   "sz",    "u",    "ul",   "ull",  "w",
        "wsz"};
    if (name == "wParam" || name == "lParam") {
        return name;
    }
    size_t end = 0;
    while (end < name.size() && std::islower(static_cast<unsigned char>(name[end])) != 0) {
        ++end;
    }
    if (end + 1 >= name.size() || std::isupper(static_cast<unsigned char>(name[end])) == 0 || prefixes.count(name.substr(0, end)) == 0) {
        return name;
    }
    std::string rest = name.substr(end);
    // `ppIFactory` is a pointer to an interface: the `I` is its type's.
    bool interfacePointer = (name.compare(0, end, "p") == 0 || name.compare(0, end, "pp") == 0) && rest.size() > 2 && rest[0] == 'I' &&
                            std::isupper(static_cast<unsigned char>(rest[1])) != 0 && std::islower(static_cast<unsigned char>(rest[2])) != 0;
    return interfacePointer ? rest.substr(1) : rest;
}

std::vector<std::string> parameterLabels(const std::vector<std::string>& names)
{
    std::vector<std::string> labels;
    std::map<std::string, int> uses;
    for (size_t i = 0; i < names.size(); ++i) {
        labels.push_back(bobName(lowerWord(withoutPrefix(names[i])), i));
        ++uses[labels.back()];
    }
    std::set<std::string> seen;
    for (size_t i = 0; i < names.size(); ++i) {
        if (uses[labels[i]] > 1) {
            labels[i] = bobName(names[i], i);
        }
    }
    for (size_t i = 0; i < names.size(); ++i) {
        while (!seen.insert(labels[i]).second) {
            labels[i] += std::to_string(i);
        }
    }
    return labels;
}

std::string interfaceClassName(const std::string& interfaceName)
{
    // AgileReference is the shareable class bobimport writes itself, not IAgileReference's own.
    static const std::set<std::string> builtIn = {"AgileReference", "Class", "Clock", "ComApartment", "Console", "ContractFailure", "ContractPart", "Cpu", "Duration", "FieldMeta", "File",
                                                  "FileMode", "Interrupts", "IoError", "Library", "MessageMeta", "NativeThread", "Reflector", "Semaphore", "Target", "TargetArchitecture", "TargetOs", "TargetProfile", "Task", "TaskPool", "Tasks", "Thread", "ThreadId",
                                                  "ThreadOptions", "ThreadPriority"};
    bool prefixed = interfaceName.size() > 1 && interfaceName[0] == 'I' && startsUpper(interfaceName.substr(1));
    std::string name = prefixed ? interfaceName.substr(1) : interfaceName + "Object";
    return builtIn.count(name) != 0 ? name + "Object" : name;
}

}
