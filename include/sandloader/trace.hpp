#pragma once
#include <format>
#include <filesystem>
#include <functional>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <windows.h>

namespace sandloader {
namespace trace_detail {
struct LastError {
    DWORD value = GetLastError();
    ~LastError() { SetLastError(value); }
};
}  // namespace trace_detail
inline std::string trace_path(const std::filesystem::path& path) noexcept {
    trace_detail::LastError preserve;
    try {
        auto bytes = path.u8string();
        return {bytes.begin(), bytes.end()};
    } catch (...) { return {}; }
}
// Lines are "[LEVEL ][SLnnn ]TEXT". operator() writes info lines, or warnings/errors when the text starts with
// "WARN "/"ERROR "; debug() prefixes "DEBUG " and reaches the sink only when this Trace has debug enabled.
// SLnnn codes are stable identifiers (README "Log codes"); the text after them may change.
class Trace {
public:
    Trace() = default;
    // Component sinks default to debug so tests observe every line; the loader passes [Log] Level.
    explicit Trace(std::function<void(std::string_view)> sink, bool debug = true)
        : sink_(std::move(sink)), debug_(debug) {}
    template <class... Args>
    void operator()(std::format_string<Args...> format, Args&&... args) const noexcept {
        trace_detail::LastError preserve;
        if (sink_) try {
                sink_(std::format(format, std::forward<Args>(args)...));
            } catch (...) {}
    }
    template <class... Args>
    void debug(std::format_string<Args...> format, Args&&... args) const noexcept {
        if (!debug_enabled()) return;
        trace_detail::LastError preserve;
        try {
            std::string line = "DEBUG ";
            std::format_to(std::back_inserter(line), format, std::forward<Args>(args)...);
            sink_(line);
        } catch (...) {}
    }
    bool debug_enabled() const noexcept { return debug_ && sink_; }

private:
    std::function<void(std::string_view)> sink_;
    bool debug_ = true;
};
}  // namespace sandloader
