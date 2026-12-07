// Options, report record and helpers shared by the SandLoaderCheck sources (check_tool*.cpp).
#pragma once
#include "sandloader/build_cache.hpp"
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace check_tool_detail {
using nlohmann::json;
namespace fs = sandloader::fs;
using sandloader::trace_path;
inline constexpr char exact_build_sha[] = "69da07ff67d05e9ded11289e597e8b8dc5855b0a429c085f37d148dc267cb2c5";
inline constexpr char exact_build_name[] = "1.0.1158.16";
struct Options {
    fs::path game, ini;
    bool json = false, deep = false, help = false;
};
struct Report {
    json data = json::object();
    std::vector<std::string> notes, warnings, errors;
};
inline std::string utf8(std::wstring_view text) { return trace_path(fs::path(text)); }
inline bool regular(const fs::path& path) {
    std::error_code ec;
    return fs::is_regular_file(path, ec);
}

// check_tool_checks.cpp
std::string file_version(const fs::path& path);
json parse_conflict(const std::string& text);
json check_ini(const fs::path& ini, const sandloader::Discovery& discovery, Report& r);
json conversion_report(const sandloader::Discovery& discovery, bool enhanced, const sandloader::ConvertOptions& options,
                       Report& r);
json resolve_entry(const fs::path& game, const sandloader::Discovery& d, const sandloader::Override& o,
                   const sandloader::Crypto* crypto, Report& r);
// check_tool_report.cpp
void run(const Options& o, const fs::path& game, const std::string& exe_name, Report& r);
}  // namespace check_tool_detail
