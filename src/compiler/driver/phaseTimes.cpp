#include "driver/phaseTimes.h"

#include <llvm/Support/Format.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>

namespace bob::driver {

void PhaseTimes::begin(const std::string& name)
{
    end();
    current_ = name;
    started_ = Clock::now();
}

void PhaseTimes::end()
{
    if (current_.empty()) {
        return;
    }
    add(current_, std::chrono::duration<double, std::milli>(Clock::now() - started_).count() - moved_);
    current_.clear();
    moved_ = 0;
}

void PhaseTimes::split(const std::string& name, double milliseconds)
{
    add(name, milliseconds);
    moved_ += milliseconds;
}

void PhaseTimes::add(const std::string& name, double milliseconds)
{
    auto known = std::find_if(phases_.begin(), phases_.end(), [&](const auto& phase) { return phase.first == name; });
    if (known != phases_.end()) {
        known->second += milliseconds;
        return;
    }
    phases_.emplace_back(name, milliseconds);
}

void PhaseTimes::print(llvm::raw_ostream& out)
{
    end();
    double total = 0;
    size_t width = 0;
    for (const auto& [name, milliseconds] : phases_) {
        total += milliseconds;
        width = std::max(width, name.size());
    }
    auto line = [&](const std::string& name, double milliseconds) {
        out << "  " << name << std::string(width - name.size(), ' ')
            << llvm::format(" %10.2f ms %5.1f%%\n", milliseconds, total > 0 ? milliseconds * 100 / total : 0.0);
    };
    out << "bobc: time by phase\n";
    for (const auto& [name, milliseconds] : phases_) {
        line(name, milliseconds);
    }
    line("total", total);
}

}
