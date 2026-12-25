#pragma once

#include "bob/tooling/workspace.h"
#include "json.h"

#include <iosfwd>
#include <optional>
#include <string>

// `bobc --serve` (docs/serve.md): JSON lines in, JSON lines out, around a Workspace.
namespace bob::serve {

// `bobc --diagnostics=json`: one object per line, as the server's diagnostics plus "path".
std::string diagnosticLines(const std::string& path, const std::vector<tooling::Problem>& problems);

class Server {
public:
    explicit Server(tooling::Workspace& workspace) : workspace_(workspace) {}

    // Reads requests until the end of `in` or `exit`; answers and notifications go to `out`.
    // Returns the process exit code.
    int run(std::istream& in, std::ostream& out);

    // One message, for tests: what it writes, one line each. `laterChange` says a newer
    // change of the same document is already queued (its diagnostics are then not pushed).
    std::vector<json::Value> handle(const json::Value& message, bool laterChange = false);
    bool exitRequested() const { return exit_; }

private:
    json::Value dispatch(const std::string& method, const json::Value& params, std::vector<json::Value>& out, bool laterChange);
    json::Value diagnosticsOf(const std::string& path);

    tooling::Workspace& workspace_;
    bool exit_ = false;
};

// Options from a JSON object (initialize / open); members that are missing keep `base`'s values.
tooling::Options optionsFrom(const json::Value& value, tooling::Options base);

// The whole process: stdin and stdout in binary mode.
int runStdio(tooling::Options defaults);

}
