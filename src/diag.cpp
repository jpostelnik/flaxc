// diag.cpp -- diagnostics (spec 4.9)
#include "diag.h"

#include <cstdio>

namespace flax {

void DiagSink::error(Loc loc, const std::string& code, const std::string& msg) {
    diags_.push_back(Diagnostic{true, loc, code, msg});
    ++errors_;
}

void DiagSink::warning(Loc loc, const std::string& code, const std::string& msg) {
    diags_.push_back(Diagnostic{false, loc, code, msg});
    ++warnings_;
}

std::string DiagSink::format(const Diagnostic& d) const {
    return filename_ + ":" + std::to_string(d.loc.line) + ":" + std::to_string(d.loc.col) +
           ": " + (d.isError ? "error" : "warning") + ": " + d.message + " [" + d.code + "]";
}

void DiagSink::print() const {
    for (const auto& d : diags_) {
        std::fprintf(stderr, "%s\n", format(d).c_str());
    }
}

}  // namespace flax
