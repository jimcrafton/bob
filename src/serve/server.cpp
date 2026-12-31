#include "server.h"

#include "bob/tooling/version.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <fcntl.h>
#ifdef _WIN32
#include <io.h>
#endif
#include <iostream>
#include <limits>
#include <mutex>
#include <thread>

namespace bob::serve {

using namespace bob::tooling;

namespace {

struct RequestError {
    std::string code;
    std::string message;
};

const json::Value& member(const json::Value& params, const char* name)
{
    const json::Value* value = params.find(name);
    if (value == nullptr) {
        throw RequestError{"serve.request", std::string("missing '") + name + "'"};
    }
    return *value;
}

std::string stringParam(const json::Value& params, const char* name)
{
    const json::Value& value = member(params, name);
    if (!value.isString()) {
        throw RequestError{"serve.request", std::string("'") + name + "' must be a string"};
    }
    return value.asString();
}

// JSON's numbers are doubles, which hold every whole number up to this one.
constexpr int64_t largestWhole = (int64_t{1} << 53) - 1;

int64_t wholeNumber(const json::Value& value, const char* name, int64_t lowest, int64_t highest)
{
    if (!value.isNumber()) {
        throw RequestError{"serve.request", std::string("'") + name + "' must be a number"};
    }
    const double number = value.asNumber();
    // Written so that NaN fails too.
    if (!(number >= static_cast<double>(lowest) && number <= static_cast<double>(highest)) || number != std::floor(number)) {
        throw RequestError{"serve.request", std::string("'") + name + "' must be a whole number from " + std::to_string(lowest) + " to " + std::to_string(highest)};
    }
    return static_cast<int64_t>(number);
}

// 0 when there is none, or something else than a number.
int64_t versionParam(const json::Value& params)
{
    const json::Value* value = params.find("version");
    return value != nullptr && value->isNumber() ? wholeNumber(*value, "version", -largestWhole, largestWhole) : 0;
}

uint32_t placeParam(const json::Value& params, const char* name)
{
    return static_cast<uint32_t>(wholeNumber(member(params, name), name, 1, std::numeric_limits<uint32_t>::max()));
}

Position positionParam(const json::Value& params)
{
    const uint32_t line = placeParam(params, "line");
    return Position{line, placeParam(params, "column")};
}

json::Value toJson(const Range& range)
{
    json::Value result = json::Value::object();
    result.set("line", range.start.line);
    result.set("column", range.start.column);
    result.set("endLine", range.end.line);
    result.set("endColumn", range.end.column);
    result.set("offset", range.offset);
    result.set("endOffset", range.endOffset);
    return result;
}

const char* severityName(Severity severity)
{
    switch (severity) {
    case Severity::warning:
        return "warning";
    case Severity::note:
        return "note";
    default:
        return "error";
    }
}

json::Value toJson(const Problem& problem)
{
    json::Value result = json::Value::object();
    result.set("range", toJson(problem.range));
    result.set("severity", severityName(problem.severity));
    result.set("code", problem.code);
    result.set("message", problem.message);
    json::Value& fixes = result.set("fixes", json::Value::array());
    for (const Fix& fix : problem.fixes) {
        json::Value& entry = fixes.push(json::Value::object());
        entry.set("range", toJson(fix.range));
        entry.set("text", fix.text);
    }
    return result;
}

json::Value toJson(const Completions& completions)
{
    json::Value result = json::Value::object();
    result.set("range", toJson(completions.range));
    result.set("receiver", completions.receiver);
    json::Value& items = result.set("items", json::Value::array());
    for (const Completion& completion : completions.items) {
        json::Value& entry = items.push(json::Value::object());
        entry.set("name", completion.name);
        entry.set("kind", completion.kind);
        entry.set("detail", completion.detail);
    }
    return result;
}

json::Value toJson(const OutlineItem& item)
{
    json::Value result = json::Value::object();
    result.set("kind", item.kind);
    result.set("name", item.name);
    result.set("detail", item.detail);
    result.set("range", toJson(item.range));
    result.set("nameRange", toJson(item.nameRange));
    json::Value& children = result.set("children", json::Value::array());
    for (const OutlineItem& child : item.children) {
        children.push(toJson(child));
    }
    return result;
}

json::Value toJson(const TypeUse& type)
{
    json::Value result = json::Value::object();
    result.set("text", type.text);
    if (type.range) {
        result.set("range", toJson(*type.range));
    }
    result.set("resolved", type.resolved);
    result.set("optional", type.optional);
    if (!type.container.empty()) {
        result.set("container", type.container);
        if (type.key != nullptr) {
            result.set("key", toJson(*type.key));
        }
        if (type.value != nullptr) {
            result.set("value", toJson(*type.value));
        }
    }
    else {
        result.set("name", type.name);
        result.set("kind", type.kind);
        result.set("module", type.module);
        result.set("namespace", type.space);
    }
    return result;
}

// A field's or parameter's type, with the declaration's attributes.
json::Value declaredTypeToJson(const TypeUse& type)
{
    json::Value result = toJson(type);
    json::Value& attributes = result.set("attributes", json::Value::array());
    for (const std::string& attribute : type.attributes) {
        attributes.push(attribute);
    }
    return result;
}

json::Value toJson(const MessageItem& message)
{
    json::Value result = json::Value::object();
    result.set("selector", message.selector);
    result.set("access", message.access);
    result.set("side", message.classSide ? "class" : "instance");
    result.set("abstract", message.isAbstract);
    result.set("open", message.isOpen);
    result.set("overrides", message.overrides);
    result.set("implements", message.implements);
    result.set("extension", message.isExtension);
    result.set("range", toJson(message.range));
    result.set("nameRange", toJson(message.nameRange));
    json::Value& parameters = result.set("parameters", json::Value::array());
    for (const ParameterItem& parameter : message.parameters) {
        json::Value& entry = parameters.push(json::Value::object());
        entry.set("keyword", parameter.keyword);
        entry.set("name", parameter.name);
        entry.set("range", toJson(parameter.range));
        entry.set("nameRange", toJson(parameter.nameRange));
        entry.set("type", declaredTypeToJson(parameter.type));
    }
    result.set("returnType", message.returnType ? toJson(*message.returnType) : json::Value());
    return result;
}

json::Value toJson(const TypeItem& item)
{
    json::Value result = json::Value::object();
    result.set("kind", item.kind);
    result.set("name", item.name);
    result.set("open", item.isOpen);
    result.set("module", item.module);
    result.set("namespace", item.space);
    result.set("range", toJson(item.range));
    result.set("nameRange", toJson(item.nameRange));
    result.set("base", item.base ? toJson(*item.base) : json::Value());
    if (!item.blanks.empty()) {
        json::Value blanks = json::Value::array();
        for (const std::string& blank : item.blanks) {
            blanks.push(blank);
        }
        result.set("blanks", std::move(blanks));
    }
    json::Value& protocols = result.set("protocols", json::Value::array());
    for (const TypeUse& protocol : item.protocols) {
        protocols.push(toJson(protocol));
    }
    json::Value& fields = result.set("fields", json::Value::array());
    for (const FieldItem& field : item.fields) {
        json::Value& entry = fields.push(json::Value::object());
        entry.set("name", field.name);
        entry.set("access", field.access);
        entry.set("range", toJson(field.range));
        entry.set("nameRange", toJson(field.nameRange));
        entry.set("type", declaredTypeToJson(field.type));
    }
    json::Value& messages = result.set("messages", json::Value::array());
    for (const MessageItem& message : item.messages) {
        messages.push(toJson(message));
    }
    return result;
}

json::Value notification(const char* method, json::Value params)
{
    json::Value result = json::Value::object();
    result.set("method", method);
    result.set("params", std::move(params));
    return result;
}

const char* const kMethods[] = {"initialize", "open", "change", "close", "diagnostics", "outline", "classes", "semanticTokens", "definition", "source", "hover", "complete", "references", "prepareRename", "rename", "shutdown", "exit"};

const char* kindName(ReferenceKind kind)
{
    switch (kind) {
    case ReferenceKind::declaration:
        return "declaration";
    case ReferenceKind::read:
        return "read";
    case ReferenceKind::write:
        return "write";
    case ReferenceKind::send:
        return "send";
    case ReferenceKind::override:
        return "override";
    case ReferenceKind::implements:
        return "implements";
    case ReferenceKind::typeUse:
        return "typeUse";
    case ReferenceKind::import:
        return "import";
    }
    return "";
}

const char* kindName(SemanticKind kind)
{
    switch (kind) {
    case SemanticKind::classType:
        return "class";
    case SemanticKind::protocol:
        return "protocol";
    case SemanticKind::record:
        return "record";
    case SemanticKind::enumType:
        return "enum";
    case SemanticKind::enumCase:
        return "enumCase";
    case SemanticKind::alias:
        return "alias";
    case SemanticKind::distinctType:
        return "distinctType";
    case SemanticKind::message:
        return "message";
    case SemanticKind::classMessage:
        return "classMessage";
    case SemanticKind::field:
        return "field";
    case SemanticKind::local:
        return "local";
    case SemanticKind::parameter:
        return "parameter";
    case SemanticKind::blockParameter:
        return "blockParameter";
    case SemanticKind::constant:
        return "constant";
    case SemanticKind::module:
        return "module";
    case SemanticKind::nameSpace:
        return "namespace";
    }
    return "";
}

json::Value toJson(const SemanticToken& token)
{
    json::Value result = json::Value::object();
    result.set("range", toJson(token.range));
    result.set("kind", kindName(token.kind));
    json::Value& modifiers = result.set("modifiers", json::Value::array());
    const std::pair<bool, const char*> all[] = {
        {token.isDeclaration, "declaration"}, {token.isReadonly, "readonly"}, {token.isMutating, "mutating"}, {token.isAbstract, "abstract"}};
    for (const auto& [isSet, name] : all) {
        if (isSet) {
            modifiers.push(name);
        }
    }
    return result;
}

json::Value toJson(const RenameRefusal& refusal)
{
    json::Value result = json::Value::object();
    result.set("code", refusal.code);
    result.set("message", refusal.message);
    if (refusal.location) {
        json::Value& location = result.set("location", json::Value::object());
        location.set("path", refusal.location->path);
        location.set("range", toJson(refusal.location->range));
    }
    return result;
}

json::Value toJson(const References& found)
{
    json::Value result = json::Value::object();
    json::Value& references = result.set("references", json::Value::array());
    for (const Reference& reference : found.references) {
        json::Value& entry = references.push(json::Value::object());
        entry.set("path", reference.location.path);
        entry.set("range", toJson(reference.location.range));
        entry.set("kind", kindName(reference.kind));
        json::Value& parts = entry.set("parts", json::Value::array());
        for (const Range& part : reference.parts) {
            parts.push(toJson(part));
        }
        if (reference.implied) {
            entry.set("implied", true);
        }
    }
    json::Value& notSearched = result.set("notSearched", json::Value::array());
    for (const std::string& module : found.notSearched) {
        notSearched.push(module);
    }
    json::Value& notAnalyzed = result.set("notAnalyzed", json::Value::array());
    for (const std::string& path : found.notAnalyzed) {
        notAnalyzed.push(path);
    }
    return result;
}

json::Value toJson(const Rename& rename)
{
    json::Value result = json::Value::object();
    if (rename.refusal) {
        result.set("refusal", toJson(*rename.refusal));
        return result;
    }
    json::Value& files = result.set("files", json::Value::array());
    for (const FileEdits& file : rename.files) {
        json::Value& entry = files.push(json::Value::object());
        entry.set("path", file.path);
        entry.set("version", file.version);
        json::Value& edits = entry.set("edits", json::Value::array());
        for (const TextEdit& edit : file.edits) {
            json::Value& item = edits.push(json::Value::object());
            item.set("range", toJson(edit.range));
            item.set("newText", edit.newText);
        }
    }
    return result;
}

// The document a queued message changes, if it changes one: a refused message doesn't, and the diagnostics of the
// change before it are still wanted.
std::optional<std::string> changedPath(const json::Value& message)
{
    const json::Value* method = message.find("method");
    const json::Value* params = message.find("params");
    if (method == nullptr || !method->isString() || params == nullptr) {
        return std::nullopt;
    }
    const std::string& name = method->asString();
    if (name != "open" && name != "change" && name != "close") {
        return std::nullopt;
    }
    const json::Value* path = params->find("path");
    if (path == nullptr || !path->isString()) {
        return std::nullopt;
    }
    if (name != "close") {
        try {
            stringParam(*params, "text");
            versionParam(*params);
        }
        catch (const RequestError&) {
            return std::nullopt;
        }
    }
    return Workspace::keyOf(path->asString());
}

}

Options optionsFrom(const json::Value& value, Options base)
{
    if (!value.isObject()) {
        throw RequestError{"serve.request", "'options' must be an object"};
    }
    if (const json::Value* paths = value.find("modulePaths")) {
        if (!paths->isArray()) {
            throw RequestError{"serve.request", "'modulePaths' must be an array of strings"};
        }
        base.modulePaths.clear();
        for (const json::Value& path : paths->items()) {
            if (!path.isString()) {
                throw RequestError{"serve.request", "'modulePaths' must be an array of strings"};
            }
            base.modulePaths.push_back(path.asString());
        }
    }
    if (value.find("profile") != nullptr) {
        base.profile = stringParam(value, "profile");
        if (base.profile != "hosted" && base.profile != "freestanding" && base.profile != "uefi") {
            throw RequestError{"serve.request", "'profile' is hosted, freestanding or uefi, not '" + base.profile + "'"};
        }
    }
    if (value.find("entry") != nullptr) {
        base.entry = stringParam(value, "entry");
    }
    if (value.find("reflectMax") != nullptr) {
        base.reflectMax = stringParam(value, "reflectMax");
    }
    if (value.find("contracts") != nullptr) {
        base.contractsOff = stringParam(value, "contracts") == "off";
    }
    return base;
}

std::string diagnosticLines(const std::string& path, const std::vector<Problem>& problems)
{
    std::string out;
    for (const Problem& problem : problems) {
        json::Value line = json::Value::object();
        line.set("path", path);
        json::Value body = toJson(problem);
        for (const auto& [key, value] : body.members()) {
            line.set(key, value);
        }
        out += json::write(line) + "\n";
    }
    return out;
}

json::Value Server::diagnosticsOf(const std::string& path)
{
    json::Value result = json::Value::object();
    result.set("path", path);
    result.set("version", workspace_.version(path));
    json::Value& list = result.set("diagnostics", json::Value::array());
    for (const Problem& problem : workspace_.diagnostics(path)) {
        list.push(toJson(problem));
    }
    return result;
}

json::Value Server::dispatch(const std::string& method, const json::Value& params, std::vector<json::Value>& out, bool laterChange)
{
    if (method == "initialize") {
        if (const json::Value* options = params.find("options")) {
            workspace_.setDefaults(optionsFrom(*options, workspace_.defaults()));
        }
        json::Value result = json::Value::object();
        result.set("name", "bobc");
        result.set("version", bobVersion());
        json::Value& methods = result.set("methods", json::Value::array());
        for (const char* name : kMethods) {
            methods.push(name);
        }
        return result;
    }
    if (method == "shutdown") {
        return json::Value();
    }
    if (method == "exit") {
        exit_ = true;
        return json::Value();
    }
    if (std::find(std::begin(kMethods), std::end(kMethods), method) == std::end(kMethods)) {
        throw RequestError{"serve.unknownMethod", "unknown method '" + method + "'"};
    }
    std::string path = stringParam(params, "path");
    if (method == "open") {
        std::optional<Options> options;
        if (const json::Value* given = params.find("options")) {
            options = optionsFrom(*given, workspace_.defaults());
        }
        const std::vector<std::string> importers = workspace_.open(path, stringParam(params, "text"), versionParam(params), std::move(options));
        if (!laterChange) {
            out.push_back(notification("diagnostics", diagnosticsOf(path)));
            for (const std::string& importer : importers) {
                out.push_back(notification("diagnostics", diagnosticsOf(importer)));
            }
        }
        return json::Value();
    }
    if (method == "source") {
        std::optional<std::string> text = Workspace::builtinSource(path);
        if (!text) {
            throw RequestError{"serve.unknownSource", "'" + path + "' isn't part of bob; open it as a file"};
        }
        json::Value result = json::Value::object();
        result.set("text", *text);
        return result;
    }
    if (!workspace_.isOpen(path)) {
        throw RequestError{"serve.unknownDocument", "'" + path + "' isn't open"};
    }
    if (method == "change") {
        // A later change concerns the same importers; their diagnostics follow the last one.
        const std::vector<std::string> importers = workspace_.change(path, stringParam(params, "text"), versionParam(params));
        if (!laterChange) {
            out.push_back(notification("diagnostics", diagnosticsOf(path)));
            for (const std::string& importer : importers) {
                out.push_back(notification("diagnostics", diagnosticsOf(importer)));
            }
        }
        return json::Value();
    }
    if (method == "close") {
        const std::vector<std::string> importers = workspace_.close(path);
        for (const std::string& importer : importers) {
            out.push_back(notification("diagnostics", diagnosticsOf(importer)));   // back to its .bobi
        }
        return json::Value();
    }
    if (method == "diagnostics") {
        return diagnosticsOf(path);
    }
    if (method == "outline") {
        json::Value result = json::Value::object();
        result.set("version", workspace_.version(path));   // the text it describes
        json::Value& items = result.set("items", json::Value::array());
        for (const OutlineItem& item : workspace_.outline(path)) {
            items.push(toJson(item));
        }
        return result;
    }
    if (method == "classes") {
        json::Value result = json::Value::object();
        result.set("version", workspace_.version(path));
        json::Value& types = result.set("types", json::Value::array());
        for (const TypeItem& item : workspace_.classes(path)) {
            types.push(toJson(item));
        }
        return result;
    }
    if (method == "semanticTokens") {
        json::Value result = json::Value::object();
        result.set("version", workspace_.version(path));
        json::Value& tokens = result.set("tokens", json::Value::array());
        for (const SemanticToken& token : workspace_.semanticTokens(path)) {
            tokens.push(toJson(token));
        }
        return result;
    }
    if (method == "definition") {
        json::Value result = json::Value::object();
        json::Value& locations = result.set("locations", json::Value::array());
        for (const Location& location : workspace_.definition(path, positionParam(params))) {
            json::Value& entry = locations.push(json::Value::object());
            entry.set("path", location.path);
            entry.set("range", toJson(location.range));
            if (location.interfaceRange) {
                json::Value& inInterface = entry.set("interface", json::Value::object());
                inInterface.set("path", location.interfacePath);
                inInterface.set("range", toJson(*location.interfaceRange));
            }
        }
        return result;
    }
    if (method == "hover") {
        std::optional<Hover> hover = workspace_.hover(path, positionParam(params));
        if (!hover) {
            return json::Value();
        }
        json::Value result = json::Value::object();
        result.set("range", toJson(hover->range));
        result.set("text", hover->text);
        return result;
    }
    if (method == "complete") {
        json::Value result = toJson(workspace_.complete(path, positionParam(params)));
        result.set("version", workspace_.version(path));
        return result;
    }
    if (method == "references") {
        const json::Value* include = params.find("includeDeclaration");
        if (include != nullptr && !include->isBool()) {
            throw RequestError{"serve.request", "'includeDeclaration' must be true or false"};
        }
        return toJson(workspace_.references(path, positionParam(params), include == nullptr || include->asBool()));
    }
    if (method == "prepareRename") {
        const PrepareRename prepared = workspace_.prepareRename(path, positionParam(params));
        json::Value result = json::Value::object();
        if (prepared.target) {
            result.set("range", toJson(prepared.target->range));
            result.set("placeholder", prepared.target->placeholder);
        }
        else if (prepared.refusal) {
            result.set("refusal", toJson(*prepared.refusal));
        }
        return result;
    }
    if (method == "rename") {
        return toJson(workspace_.rename(path, positionParam(params), stringParam(params, "newName")));
    }
    throw RequestError{"serve.unknownMethod", "unknown method '" + method + "'"};
}

std::vector<json::Value> Server::handle(const json::Value& message, bool laterChange)
{
    std::vector<json::Value> out;
    const json::Value* id = message.isObject() ? message.find("id") : nullptr;
    json::Value result;
    std::optional<RequestError> error;
    try {
        if (!message.isObject()) {
            throw RequestError{"serve.request", "a message is a JSON object"};
        }
        const json::Value* method = message.find("method");
        if (method == nullptr || !method->isString()) {
            throw RequestError{"serve.request", "missing 'method'"};
        }
        const json::Value* params = message.find("params");
        static const json::Value noParams = json::Value::object();
        if (params != nullptr && !params->isObject()) {
            throw RequestError{"serve.request", "'params' must be an object"};
        }
        result = dispatch(method->asString(), params != nullptr ? *params : noParams, out, laterChange);
    }
    catch (const RequestError& requestError) {
        error = requestError;
    }
    catch (const std::exception& exception) {
        error = RequestError{"serve.internal", exception.what()};
    }
    if (id != nullptr) {
        json::Value answer = json::Value::object();
        answer.set("id", *id);
        if (error) {
            json::Value& body = answer.set("error", json::Value::object());
            body.set("code", error->code);
            body.set("message", error->message);
        }
        else {
            answer.set("result", std::move(result));
        }
        out.insert(out.begin(), std::move(answer));
    }
    else if (error) {
        json::Value params = json::Value::object();
        params.set("code", error->code);
        params.set("message", error->message);
        out.push_back(notification("error", std::move(params)));
    }
    return out;
}

int Server::run(std::istream& in, std::ostream& out)
{
    struct Entry {
        std::optional<json::Value> message;
        std::string parseError;
    };
    struct Queue {
        std::mutex mutex;
        std::condition_variable ready;
        std::deque<Entry> entries;
        bool ended = false;
    };
    auto queue = std::make_shared<Queue>();
    std::thread reader([queue, &in] {
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.find_first_not_of(" \t") == std::string::npos) {
                continue;
            }
            Entry entry;
            entry.message = json::parse(line, entry.parseError);
            std::lock_guard lock(queue->mutex);
            queue->entries.push_back(std::move(entry));
            queue->ready.notify_one();
        }
        std::lock_guard lock(queue->mutex);
        queue->ended = true;
        queue->ready.notify_one();
    });

    auto write = [&out](const json::Value& value) {
        out << json::write(value) << '\n';
        out.flush();
    };
    while (!exit_) {
        Entry entry;
        bool laterChange = false;
        {
            std::unique_lock lock(queue->mutex);
            queue->ready.wait(lock, [&] { return !queue->entries.empty() || queue->ended; });
            if (queue->entries.empty()) {
                break;
            }
            entry = std::move(queue->entries.front());
            queue->entries.pop_front();
            if (entry.message) {
                if (std::optional<std::string> path = changedPath(*entry.message)) {
                    for (const Entry& later : queue->entries) {
                        if (later.message && changedPath(*later.message) == path) {
                            laterChange = true;
                            break;
                        }
                    }
                }
            }
        }
        if (!entry.message) {
            json::Value params = json::Value::object();
            params.set("code", "serve.parse");
            params.set("message", entry.parseError);
            write(notification("error", std::move(params)));
            continue;
        }
        for (const json::Value& line : handle(*entry.message, laterChange)) {
            write(line);
        }
    }

    bool ended = false;
    {
        std::lock_guard lock(queue->mutex);
        ended = queue->ended;
    }
    if (ended) {
        reader.join();
    }
    else {
        // `exit` while stdin is still open: the reader is blocked in getline and owns only the queue.
        reader.detach();
    }
    return 0;
}

int runStdio(Options defaults)
{
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    Workspace workspace;
    workspace.setDefaults(std::move(defaults));
    Server server(workspace);
    return server.run(std::cin, std::cout);
}

}
