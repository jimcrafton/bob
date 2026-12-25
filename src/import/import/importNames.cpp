#include "import/importNames.h"

#include "lexer/lexer.h"

#include <cctype>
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

std::string withoutPrefix(const std::string& name)
{
    static const char* const prefixes[] = {"lpsz", "lpfn", "lpcw", "lpc", "lp", "psz", "pfn", "cch", "dw", "cb", "sz", "h", "n", "u", "b", "w", "l", "p", "f", "i"};
    if (name == "wParam" || name == "lParam") {
        return name;
    }
    for (const char* prefix : prefixes) {
        std::string p = prefix;
        if (name.size() > p.size() + 1 && name.compare(0, p.size(), p) == 0 && std::isupper(static_cast<unsigned char>(name[p.size()])) != 0) {
            return name.substr(p.size());
        }
    }
    return name;
}

std::vector<std::string> parameterLabels(const std::vector<std::string>& names)
{
    std::vector<std::string> labels;
    for (int pass = 0; pass < 2; ++pass) {
        labels.clear();
        std::set<std::string> seen;
        bool unique = true;
        for (size_t i = 0; i < names.size(); ++i) {
            std::string label = bobName(pass == 0 ? withoutPrefix(names[i]) : names[i], i);
            while (!seen.insert(label).second) {
                unique = false;
                label += std::to_string(i);
            }
            labels.push_back(label);
        }
        if (unique) {
            break;
        }
    }
    return labels;
}

std::string interfaceClassName(const std::string& interfaceName)
{
    // AgileReference is the shareable class bobimport writes itself, not IAgileReference's own.
    static const std::set<std::string> builtIn = {"AgileReference", "Class", "Clock", "Console", "ContractFailure", "ContractPart", "Cpu", "Duration", "FieldMeta", "File",
                                                  "FileMode", "Interrupts", "IoError", "Library", "MessageMeta", "Reflector", "Semaphore", "Task", "TaskPool", "Tasks"};
    bool prefixed = interfaceName.size() > 1 && interfaceName[0] == 'I' && startsUpper(interfaceName.substr(1));
    std::string name = prefixed ? interfaceName.substr(1) : interfaceName + "Object";
    return builtIn.count(name) != 0 ? name + "Object" : name;
}

}
