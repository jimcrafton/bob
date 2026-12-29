#pragma once

#include <chrono>
#include <string>
#include <utility>
#include <vector>

namespace llvm {
class raw_ostream;
}

namespace bob::driver {

// Where a compile's time goes (`--time-phases`): consecutive phases, each lasting until the next begins.
class PhaseTimes {
public:
    // A phase that comes again adds to its first time.
    void begin(const std::string& name);
    void end();
    // Moves `milliseconds` of the current phase to one of its own, listed before it.
    void split(const std::string& name, double milliseconds);
    void print(llvm::raw_ostream& out);

private:
    using Clock = std::chrono::steady_clock;

    void add(const std::string& name, double milliseconds);

    std::vector<std::pair<std::string, double>> phases_;
    std::string current_;
    Clock::time_point started_;
    double moved_ = 0;
};

}
