// diag.h -- diagnostics (spec 4.9)
//
// Every error and warning in the compiler goes through DiagSink. Messages are
// printed as "<file>:<line>:<col>: error|warning: <message> [<code>]".
#pragma once
#include <string>
#include <vector>

namespace flax {

struct Loc {
    int line = 0;  // 1-based; 0 = unknown
    int col = 0;   // 1-based
};

struct Diagnostic {
    bool isError = true;
    Loc loc;
    std::string code;     // "E003", "W001", ...
    std::string message;
};

class DiagSink {
public:
    explicit DiagSink(std::string filename) : filename_(std::move(filename)) {}

    void error(Loc loc, const std::string& code, const std::string& msg);
    void warning(Loc loc, const std::string& code, const std::string& msg);

    int errorCount() const { return errors_; }
    int warningCount() const { return warnings_; }
    bool hasErrors() const { return errors_ > 0; }
    const std::vector<Diagnostic>& all() const { return diags_; }

    // Print every diagnostic to stderr in the spec format, in emission order.
    void print() const;
    std::string format(const Diagnostic& d) const;

private:
    std::string filename_;
    std::vector<Diagnostic> diags_;
    int errors_ = 0;
    int warnings_ = 0;
};

// Thrown for compiler bugs (spec 17.3: exit code 2). Never for user errors.
struct InternalError {
    std::string message;
};

}  // namespace flax
