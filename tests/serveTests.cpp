#include "server.h"
#include "referenceFixtures.h"
#include "toolingFixtures.h"

#include "driver/driver.h"
#include "driver/driverOptions.h"

#include <llvm/Support/raw_ostream.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <list>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

// `bobc --serve` (src/serve, docs/serve.md).
namespace {

using bob::tooling::Position;
using bob::tooling::Workspace;
namespace json = bob::serve::json;
using namespace fixtures;

json::Value parsed(const std::string& line)
{
    std::string error;
    std::optional<json::Value> value = json::parse(line, error);
    EXPECT_TRUE(value.has_value()) << error << ": " << line;
    return value.value_or(json::Value());
}

// Says when the server's reader has taken all of it.
class Input : public std::stringbuf {
public:
    explicit Input(const std::string& text) : std::stringbuf(text) {}
    void waitUntilRead() { read_.get_future().wait(); }

protected:
    int_type underflow() override
    {
        const int_type next = std::stringbuf::underflow();
        if (next == traits_type::eof() && !std::exchange(ended_, true)) {
            read_.set_value();
        }
        return next;
    }

private:
    std::promise<void> read_;
    bool ended_ = false;
};

// Holds the first answer back until then, so what the server coalesces doesn't depend on timing.
class Output : public std::stringbuf {
public:
    explicit Output(Input& input) : input_(input) {}

protected:
    int sync() override
    {
        if (!std::exchange(waited_, true)) {
            input_.waitUntilRead();
        }
        return std::stringbuf::sync();
    }

private:
    Input& input_;
    bool waited_ = false;
};

std::vector<json::Value> runServer(const std::string& input, Workspace& workspace)
{
    // After `exit` the reader may still be using its stream, as `bobc` leaves it reading stdin.
    struct Stream {
        explicit Stream(const std::string& text) : buffer(text) {}
        Input buffer;
        std::istream stream{&buffer};
    };
    static std::list<Stream> streams;
    Stream& in = streams.emplace_back(input);
    Output buffer(in.buffer);
    std::ostream out(&buffer);
    bob::serve::Server server(workspace);
    EXPECT_EQ(server.run(in.stream, out), 0);
    std::vector<json::Value> lines;
    std::istringstream written(buffer.str());
    std::string line;
    while (std::getline(written, line)) {
        lines.push_back(parsed(line));
    }
    return lines;
}

std::string request(int id, const std::string& method, json::Value params)
{
    json::Value message = json::Value::object();
    if (id != 0) {
        message.set("id", id);
    }
    message.set("method", method);
    message.set("params", std::move(params));
    return json::write(message) + "\n";
}

json::Value document(const std::string& path, const std::string& text, int version)
{
    json::Value params = json::Value::object();
    params.set("path", path);
    params.set("text", text);
    params.set("version", version);
    return params;
}

json::Value at(const std::string& path, Position position)
{
    json::Value params = json::Value::object();
    params.set("path", path);
    params.set("line", position.line);
    params.set("column", position.column);
    return params;
}

}

TEST(ServeJson, ParsesAndWrites)
{
    std::string error;
    std::optional<json::Value> value = json::parse(R"({"a": [1, 2.5, -3e2, true, null], "s": "q\"\\\n\u00e9\ud83d\ude00"})", error);
    ASSERT_TRUE(value) << error;
    const json::Value* a = value->find("a");
    ASSERT_TRUE(a != nullptr && a->isArray());
    EXPECT_EQ(a->items().size(), 5u);
    EXPECT_EQ(a->items()[2].asNumber(), -300);
    EXPECT_EQ(value->find("s")->asString(), "q\"\\\n\xC3\xA9\xF0\x9F\x98\x80");
    EXPECT_EQ(json::write(*value), "{\"a\":[1,2.5,-300,true,null],\"s\":\"q\\\"\\\\\\n\xC3\xA9\xF0\x9F\x98\x80\"}");

    for (const char* bad : {"{", "[1,]", "{\"a\" 1}", "tru", "\"\\ud800\"", "1 2", "\"a\nb\""}) {
        EXPECT_FALSE(json::parse(bad, error)) << bad;
    }
}

TEST(ServeServer, ChangingAnOpenModulePushesItsImportersDiagnostics)
{
    TilesModule tiles(true);
    std::string app = "program app, 1.0.0\nimport tiles, 1.0;\n{\n    msg main: (args: array) -> int32 { t: Tile; return t area; }\n}\n";
    std::string renamed = tiles.text;
    renamed.replace(renamed.find("area"), 4, "surface");
    std::string appPath = (tiles.folder / "app.bob").string();
    Workspace workspace;
    bob::tooling::Options options;
    options.modulePaths.push_back((tiles.folder / "bin").string());
    workspace.setDefaults(options);
    std::string input = request(0, "open", document(appPath, app, 1)) + request(0, "open", document(tiles.source.string(), tiles.text, 1)) +
                        request(0, "change", document(tiles.source.string(), renamed, 2)) + request(1, "shutdown", json::Value::object()) +
                        request(0, "exit", json::Value::object());
    std::vector<json::Value> lines = runServer(input, workspace);
    // app; tiles' open is coalesced into its change; tiles then app; shutdown's answer.
    ASSERT_EQ(lines.size(), 4u);
    EXPECT_TRUE(lines[0].find("params")->find("diagnostics")->items().empty()) << json::write(lines[0]);
    const json::Value* last = lines[2].find("params");
    ASSERT_NE(last, nullptr);
    EXPECT_EQ(last->find("path")->asString(), appPath);
    EXPECT_FALSE(last->find("diagnostics")->items().empty()) << json::write(lines[2]);
}

TEST(ServeServer, AnswersRequestsAndPushesDiagnostics)
{
    Workspace workspace;
    std::string text = kShop;
    std::string input = request(1, "initialize", json::Value::object()) + request(0, "open", document("shop.bob", text, 3)) +
                        request(2, "definition", at("shop.bob", positionOf(text, "cost", 1))) +
                        request(3, "hover", at("shop.bob", positionOf(text, "total", 1))) + request(4, "outline", at("shop.bob", Position{1, 1})) +
                        request(5, "definition", at("other.bob", Position{1, 1})) + request(6, "frobnicate", json::Value::object()) +
                        "this isn't json\n" + request(7, "definition", json::Value::object()) + request(8, "shutdown", json::Value::object()) +
                        request(0, "exit", json::Value::object()) + request(9, "shutdown", json::Value::object());
    std::vector<json::Value> lines = runServer(input, workspace);
    ASSERT_EQ(lines.size(), 10u);

    EXPECT_EQ(lines[0].find("id")->asNumber(), 1);
    EXPECT_EQ(lines[0].find("result")->find("name")->asString(), "bobc");

    EXPECT_EQ(lines[1].find("method")->asString(), "diagnostics");
    EXPECT_EQ(lines[1].find("params")->find("version")->asNumber(), 3);
    EXPECT_TRUE(lines[1].find("params")->find("diagnostics")->items().empty());

    const json::Value& locations = *lines[2].find("result")->find("locations");
    ASSERT_EQ(locations.items().size(), 1u);
    EXPECT_EQ(locations.items()[0].find("range")->find("line")->asNumber(), 5);

    EXPECT_EQ(lines[3].find("result")->find("text")->asString(), "local total: int64");
    EXPECT_EQ(lines[4].find("result")->find("items")->items().size(), 1u);
    EXPECT_EQ(lines[4].find("result")->find("version")->asNumber(), 3) << "the text the outline describes";
    EXPECT_EQ(lines[5].find("error")->find("code")->asString(), "serve.unknownDocument");
    EXPECT_EQ(lines[6].find("error")->find("code")->asString(), "serve.unknownMethod");
    EXPECT_EQ(lines[7].find("method")->asString(), "error");
    EXPECT_EQ(lines[7].find("params")->find("code")->asString(), "serve.parse");
    EXPECT_EQ(lines[8].find("error")->find("code")->asString(), "serve.request");
    EXPECT_EQ(lines[9].find("id")->asNumber(), 8) << "nothing after exit is read";
    EXPECT_TRUE(lines[9].find("result")->isNull());
}

// P33-08: a number that doesn't fit is refused, not converted.
TEST(ServeServer, RefusesNumbersOutOfRange)
{
    Workspace workspace;
    bob::serve::Server server(workspace);
    auto answer = [&](const std::string& line) {
        std::vector<json::Value> out = server.handle(parsed(line), false);
        return out.empty() ? json::Value() : out[0];
    };
    auto refusal = [](const json::Value& answered) {
        const json::Value* error = answered.find("error");
        return error == nullptr ? std::string() : error->find("code")->asString() + ": " + error->find("message")->asString();
    };
    auto change = [](const std::string& method, const std::string& version) {
        return R"({"id": 1, "method": ")" + method + R"(", "params": {"path": "shop.bob", "text": "", "version": )" + version + "}}";
    };
    const std::string wrongVersion = "serve.request: 'version' must be a whole number from -9007199254740991 to 9007199254740991";
    const char* const wrongVersions[] = {"1e300", "-1e300", "1.5", "9007199254740992", "9223372036854775808"};
    for (const char* version : wrongVersions) {
        EXPECT_EQ(refusal(answer(change("open", version))), wrongVersion) << version;
        EXPECT_FALSE(workspace.isOpen("shop.bob")) << version;
    }
    ASSERT_EQ(refusal(answer(request(1, "open", document("shop.bob", kShop, 3)))), "");
    for (const char* version : wrongVersions) {
        EXPECT_EQ(refusal(answer(change("change", version))), wrongVersion) << version;
        EXPECT_EQ(workspace.version("shop.bob"), 3) << version;
    }
    for (const char* method : {"definition", "hover", "complete", "references", "prepareRename", "rename"}) {
        auto ask = [&](const std::string& line, const std::string& column) {
            return refusal(answer(R"({"id": 1, "method": ")" + std::string(method) + R"(", "params": {"path": "shop.bob", "newName": "other", "line": )" + line +
                                  R"(, "column": )" + column + "}}"));
        };
        for (const char* number : {"0", "-1", "0.5", "1.5", "4294967296", "4294967297", "1e300", "-1e300"}) {
            EXPECT_EQ(ask(number, "1"), "serve.request: 'line' must be a whole number from 1 to 4294967295") << method << " " << number;
            EXPECT_EQ(ask("1", number), "serve.request: 'column' must be a whole number from 1 to 4294967295") << method << " " << number;
        }
        EXPECT_EQ(ask("\"1\"", "1"), "serve.request: 'line' must be a number") << method;
        // Past the end isn't an error.
        EXPECT_EQ(ask("4294967295", "4294967295"), "") << method;
        EXPECT_EQ(ask("1", "4294967295"), "") << method;
        EXPECT_EQ(ask("1.0", "1e0"), "") << method;
    }
    for (const auto& [text, version] : std::initializer_list<std::pair<const char*, int64_t>>{{"9007199254740991", 9007199254740991}, {"-9007199254740991", -9007199254740991}, {"null", 0}}) {
        EXPECT_EQ(refusal(answer(change("change", text))), "") << text;
        EXPECT_EQ(workspace.version("shop.bob"), version) << text;
    }
    std::string error;
    EXPECT_FALSE(json::parse("1e999", error)) << "no infinity";
    EXPECT_FALSE(json::parse("NaN", error));
}

// The diagnostics of a change wait for a later one of the document, but not for one that's refused.
TEST(ServeServer, RefusedChangeDoesntReplaceTheOneBefore)
{
    for (const std::string refused : {R"({"method": "change", "params": {"path": "shop.bob", "text": "", "version": 1e300}})",
                                      R"({"method": "change", "params": {"path": "shop.bob", "version": 3}})"}) {
        Workspace workspace;
        const std::string input = request(0, "open", document("shop.bob", kShop, 1)) + request(0, "change", document("shop.bob", kShop, 2)) + refused + "\n";
        const std::vector<json::Value> lines = runServer(input, workspace);
        ASSERT_GE(lines.size(), 2u);
        const json::Value& last = lines[lines.size() - 2];
        EXPECT_EQ(last.find("method")->asString(), "diagnostics") << refused;
        EXPECT_EQ(last.find("params")->find("version")->asNumber(), 2) << refused;
        EXPECT_EQ(lines.back().find("params")->find("code")->asString(), "serve.request") << refused;
    }
}

TEST(ServeServer, SourceGivesTheTextOfTheCore)
{
    Workspace workspace;
    const auto source = [](const char* path) {
        json::Value params = json::Value::object();
        params.set("path", path);
        return params;
    };
    const std::vector<json::Value> lines = runServer(request(1, "source", source("bob:core/scalar.bob")) + request(2, "source", source("shop.bob")) +
                                                         request(3, "source", source("bob:core/containers.bob")), workspace);
    ASSERT_EQ(lines.size(), 3u);
    EXPECT_NE(lines[0].find("result")->find("text")->asString().find("module core.scalar"), std::string::npos);
    EXPECT_EQ(lines[1].find("error")->find("code")->asString(), "serve.unknownSource");
    EXPECT_NE(lines[2].find("result")->find("text")->asString().find("module core.containers"), std::string::npos);
}

TEST(ServeServer, QueuedChangesAnalyzeOnlyTheLatestText)
{
    Workspace workspace;
    std::string good = kShop;
    std::string bad = "program shop, 1.0.0\n{\n    msg main: (args: array) -> int32 { return \"x\"; }\n}\n";
    // All queued before the server reads them: only the last change's diagnostics are pushed.
    std::string input = request(0, "open", document("shop.bob", good, 1)) + request(0, "change", document("shop.bob", bad, 2)) +
                        request(0, "change", document("shop.bob", good, 3)) + request(0, "change", document("shop.bob", bad, 4));
    bob::serve::Server server(workspace);
    std::vector<json::Value> pushed;
    std::vector<std::string> lines;
    std::istringstream in(input);
    for (std::string line; std::getline(in, line);) {
        lines.push_back(line);
    }
    for (size_t i = 0; i < lines.size(); ++i) {
        for (json::Value& out : server.handle(parsed(lines[i]), i + 1 < lines.size())) {
            pushed.push_back(std::move(out));
        }
    }
    ASSERT_EQ(pushed.size(), 1u);
    EXPECT_EQ(pushed[0].find("params")->find("version")->asNumber(), 4);
    EXPECT_FALSE(pushed[0].find("params")->find("diagnostics")->items().empty());

    // Through run(), the same input gives one push per document at most when it is all queued; at least the last is there.
    Workspace fresh;
    std::vector<json::Value> all = runServer(input, fresh);
    ASSERT_FALSE(all.empty());
    EXPECT_EQ(all.back().find("params")->find("version")->asNumber(), 4);
}

TEST(ServeServer, OptionsComeFromInitializeAndOpen)
{
    json::Value options = json::Value::object();
    json::Value& paths = options.set("modulePaths", json::Value::array());
    paths.push("a");
    paths.push("b");
    options.set("profile", "uefi");
    options.set("contracts", "off");
    bob::tooling::Options result = bob::serve::optionsFrom(options, bob::tooling::Options{});
    EXPECT_EQ(result.modulePaths, (std::vector<std::string>{"a", "b"}));
    EXPECT_EQ(result.profile, "uefi");
    EXPECT_TRUE(result.contractsOff);
    EXPECT_EQ(result.reflectMax, "invoke");

    Workspace workspace;
    json::Value params = document("p.bob", kShop, 1);
    json::Value bad = json::Value::object();
    bad.set("profile", "mainframe");
    params.set("options", bad);
    std::vector<json::Value> lines = runServer(request(1, "open", params), workspace);
    ASSERT_EQ(lines.size(), 1u);
    EXPECT_EQ(lines[0].find("error")->find("code")->asString(), "serve.request");
    EXPECT_FALSE(workspace.isOpen("p.bob"));
}

TEST(ServeServer, DriverWritesDiagnosticsAsJsonLines)
{
    std::filesystem::path folder = std::filesystem::temp_directory_path() / "bobDiagnosticsJson";
    std::filesystem::create_directories(folder);
    std::filesystem::path path = folder / "p.bob";
    std::string text = "program p, 1.0.0\n"
                       "{\n"
                       "    class Gauge { private { raw: int64; } msg level := (n: int64) { raw := n; } }\n"
                       "    msg main: (args: array) -> int32 { g: Gauge; g level: 3; return missing; }\n"
                       "}\n";
    std::ofstream(path, std::ios::binary) << text;

    bob::driver::DriverOptions options;
    std::vector<std::string> args{"--diagnostics=json", "--syntax-only", path.string()};
    ASSERT_FALSE(bob::driver::parseDriverArguments(args, options));
    EXPECT_TRUE(options.diagnosticsJson);
    options.syntaxOnly = false;
    options.dumpLlvm = true;   // analyze, write nothing
    std::string output;
    std::string errors;
    llvm::raw_string_ostream out(output);
    llvm::raw_string_ostream err(errors);
    bob::driver::Driver driver(out, err);
    EXPECT_NE(driver.run(options), 0);
    err.flush();

    std::vector<json::Value> lines;
    std::istringstream written(errors);
    std::string line;
    while (std::getline(written, line)) {
        if (line.rfind("{", 0) == 0) {
            lines.push_back(parsed(line));
        }
        else {
            EXPECT_EQ(line, "2 errors");
        }
    }
    ASSERT_EQ(lines.size(), 2u) << errors;
    EXPECT_EQ(lines[0].find("path")->asString(), path.string());
    EXPECT_EQ(lines[0].find("severity")->asString(), "error");
    EXPECT_EQ(lines[0].find("code")->asString(), "sema.setterSyntax");
    const json::Value* range = lines[0].find("range");
    ASSERT_NE(range, nullptr);
    EXPECT_EQ(range->find("line")->asNumber(), positionOf(text, "level:").line);
    EXPECT_EQ(range->find("column")->asNumber(), positionOf(text, "level:").column);
    const json::Value* fixes = lines[0].find("fixes");
    ASSERT_NE(fixes, nullptr);
    ASSERT_EQ(fixes->items().size(), 1u);
    EXPECT_EQ(fixes->items()[0].find("text")->asString(), "level :=");
    EXPECT_EQ(fixes->items()[0].find("range")->find("line")->asNumber(), 4);
    EXPECT_NE(lines[1].find("message")->asString().find("missing"), std::string::npos);
    EXPECT_TRUE(lines[1].find("fixes")->items().empty());
    std::filesystem::remove_all(folder);
}

TEST(ServeServer, DriverTakesServeWithoutAnInput)
{
    bob::driver::DriverOptions options;
    std::vector<std::string> args{"--serve", "--module-path=out", "--profile=uefi"};
    EXPECT_FALSE(bob::driver::parseDriverArguments(args, options));
    EXPECT_TRUE(options.serve);
    EXPECT_EQ(options.entrySymbol, "efi_main");

    bob::driver::DriverOptions withInput;
    std::vector<std::string> both{"--serve", "a.bob"};
    std::optional<std::string> error = bob::driver::parseDriverArguments(both, withInput);
    ASSERT_TRUE(error);
    EXPECT_NE(error->find("--serve takes no input"), std::string::npos);
}

TEST(ServeServer, SemanticTokensAnswerAsJson)
{
    Workspace workspace;
    const std::string text = "program p\n{\n    @[constant] LIMIT := 3;\n    msg main -> int32 { return LIMIT; }\n}\n";
    json::Value path = json::Value::object();
    path.set("path", "p.bob");
    json::Value other = json::Value::object();
    other.set("path", "q.bob");
    workspace.open("p.bob", text, 7);
    const std::vector<json::Value> lines = runServer(request(1, "semanticTokens", path) + request(2, "semanticTokens", other) + request(3, "initialize", json::Value::object()), workspace);
    ASSERT_EQ(lines.size(), 3u);
    EXPECT_EQ(lines[0].find("result")->find("version")->asNumber(), 7);
    const std::vector<json::Value>& tokens = lines[0].find("result")->find("tokens")->items();
    ASSERT_EQ(tokens.size(), 4u);
    EXPECT_EQ(tokens[1].find("kind")->asString(), "constant");
    ASSERT_EQ(tokens[1].find("modifiers")->items().size(), 2u);
    EXPECT_EQ(tokens[1].find("modifiers")->items()[0].asString(), "declaration");
    EXPECT_EQ(tokens[1].find("modifiers")->items()[1].asString(), "readonly");
    EXPECT_EQ(tokens[1].find("range")->find("line")->asNumber(), 3);
    EXPECT_EQ(tokens[1].find("range")->find("column")->asNumber(), 17);
    EXPECT_EQ(lines[1].find("error")->find("code")->asString(), "serve.unknownDocument");
    const std::vector<json::Value>& methods = lines[2].find("result")->find("methods")->items();
    EXPECT_TRUE(std::any_of(methods.begin(), methods.end(), [](const json::Value& method) { return method.asString() == "semanticTokens"; }));
}

TEST(ServeServer, ReferencesAndRenameAnswerAsJson)
{
    Three open;
    const std::string shapes = fixtures::at("shapes");
    const std::string app = fixtures::at("app");
    const auto ask = [&](const std::string& path, const std::string& text, const std::string& word) { return at(path, positionOf(text, word)); };
    json::Value withoutDeclaration = ask(shapes, kShapes, "from: (");
    withoutDeclaration.set("includeDeclaration", false);
    json::Value wrong = ask(shapes, kShapes, "from: (");
    wrong.set("includeDeclaration", "yes");
    json::Value rename = ask(shapes, kShapes, "from: (");
    rename.set("newName", "start:end:every:");
    json::Value collision = ask(shapes, kShapes, "label");
    collision.set("newName", "twice");
    const std::vector<json::Value> lines =
        runServer(request(1, "references", ask(shapes, kShapes, "from: (")) + request(2, "references", withoutDeclaration) + request(3, "references", wrong) +
                      request(4, "references", ask(shapes, kShapes, "do:")) + request(5, "prepareRename", ask(app, kApp, "to: 9")) +
                      request(6, "prepareRename", ask(app, kApp, "LIMIT Shape")) + request(7, "rename", rename) + request(8, "rename", collision) +
                      request(9, "rename", ask(app, kApp, "to: 9")) + request(10, "initialize", json::Value::object()),
                  open.workspace);
    ASSERT_EQ(lines.size(), 10u);
    const std::vector<json::Value>& references = lines[0].find("result")->find("references")->items();
    ASSERT_EQ(references.size(), 2u);
    EXPECT_EQ(references[0].find("path")->asString(), app);
    EXPECT_EQ(references[0].find("kind")->asString(), "send");
    EXPECT_EQ(references[0].find("parts")->items().size(), 3u);
    EXPECT_EQ(references[0].find("range")->find("line")->asNumber(), 30);
    EXPECT_EQ(references[0].find("implied"), nullptr);
    EXPECT_EQ(references[1].find("kind")->asString(), "declaration");
    EXPECT_TRUE(lines[0].find("result")->find("notSearched")->items().empty());
    EXPECT_TRUE(lines[0].find("result")->find("notAnalyzed")->items().empty());
    EXPECT_EQ(lines[1].find("result")->find("references")->items().size(), 1u);
    EXPECT_EQ(lines[2].find("error")->find("code")->asString(), "serve.request");
    EXPECT_TRUE(lines[3].find("result")->find("references")->items()[0].find("implied")->asBool());

    EXPECT_EQ(lines[4].find("result")->find("placeholder")->asString(), "from:to:step:");
    EXPECT_EQ(lines[4].find("result")->find("range")->find("line")->asNumber(), 30);
    EXPECT_EQ(lines[5].find("result")->find("refusal")->find("code")->asString(), "rename.inText");

    const std::vector<json::Value>& files = lines[6].find("result")->find("files")->items();
    ASSERT_EQ(files.size(), 2u);
    EXPECT_EQ(files[0].find("path")->asString(), app);
    EXPECT_EQ(files[0].find("version")->asNumber(), 1);
    ASSERT_EQ(files[0].find("edits")->items().size(), 3u);
    EXPECT_EQ(files[0].find("edits")->items()[2].find("newText")->asString(), "every:");
    EXPECT_EQ(files[1].find("edits")->items().size(), 4u);   // and `from: ` in front of the first parameter's type
    const json::Value* refusal = lines[7].find("result")->find("refusal");
    ASSERT_NE(refusal, nullptr);
    EXPECT_EQ(lines[7].find("result")->find("files"), nullptr);
    EXPECT_EQ(refusal->find("code")->asString(), "rename.collision");
    EXPECT_EQ(refusal->find("location")->find("path")->asString(), shapes);
    EXPECT_EQ(refusal->find("location")->find("range")->find("line")->asNumber(), 19);
    EXPECT_EQ(lines[8].find("error")->find("code")->asString(), "serve.request");
    const std::vector<json::Value>& methods = lines[9].find("result")->find("methods")->items();
    for (const char* name : {"references", "prepareRename", "rename"}) {
        EXPECT_TRUE(std::any_of(methods.begin(), methods.end(), [&](const json::Value& method) { return method.asString() == name; })) << name;
    }
}

TEST(ServeServer, ClassesAnswersAsJson)
{
    Workspace workspace;
    std::vector<json::Value> lines = runServer(request(0, "open", document("scene.bob", kScene, 3)) + request(1, "classes", at("scene.bob", {1, 1})) +
                                                   request(2, "classes", at("other.bob", {1, 1})),
                                               workspace);
    ASSERT_EQ(lines.size(), 3u);
    const json::Value* result = lines[1].find("result");
    ASSERT_NE(result, nullptr);
    EXPECT_EQ(result->find("version")->asNumber(), 3);
    const std::vector<json::Value>& types = result->find("types")->items();
    ASSERT_EQ(types.size(), 6u);
    EXPECT_TRUE(types[4].find("base")->isNull());
    EXPECT_EQ(types[5].find("base")->find("name")->asString(), "Shape");
    const json::Value& byName = types[4].find("fields")->items()[2];
    EXPECT_EQ(byName.find("access")->asString(), "public");
    const json::Value* type = byName.find("type");
    EXPECT_EQ(type->find("text")->asString(), "hashtable keys: string values: [array of: Shape?]");
    EXPECT_EQ(type->find("container")->asString(), "hashtable");
    EXPECT_EQ(type->find("name"), nullptr);
    EXPECT_EQ(type->find("key")->find("name")->asString(), "string");
    EXPECT_EQ(type->find("value")->find("container")->asString(), "array");
    EXPECT_TRUE(type->find("value")->find("value")->find("optional")->asBool());
    EXPECT_EQ(types[4].find("fields")->items()[6].find("type")->find("attributes")->items()[0].asString(), "weak");
    const json::Value& sides = types[4].find("messages")->items()[1];
    EXPECT_EQ(sides.find("selector")->asString(), "sidesOf:plus:");
    EXPECT_EQ(sides.find("side")->asString(), "class");
    EXPECT_EQ(sides.find("parameters")->items().size(), 2u);
    EXPECT_EQ(lines[2].find("error")->find("code")->asString(), "serve.unknownDocument");
}
