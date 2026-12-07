#include "sandloader/settings.hpp"
#include "sandloader/trace.hpp"
#include <windows.h>
#include <format>

namespace sandloader::settings {
namespace {
constexpr char embedded_ini[] = {
#include "default_ini.inc"
};
std::wstring_view trim(std::wstring_view text) {
    while (!text.empty() && (text.front() == L' ' || text.front() == L'\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == L' ' || text.back() == L'\t')) text.remove_suffix(1);
    return text;
}
bool same(std::wstring_view text, std::wstring_view lower) {
    if (text.size() != lower.size()) return false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        auto c = text[i];
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        if (c != lower[i]) return false;
    }
    return true;
}
std::string narrow(std::wstring_view text) {
    std::string out;
    for (auto c : text) out += c >= 0x20 && c < 0x7f ? static_cast<char>(c) : '?';
    return out;
}
// Writes the default only when no file exists; an existing INI is never replaced.
bool create_default(const std::filesystem::path& ini, std::vector<std::string>& warnings) {
    auto file = CreateFileW(ini.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        auto error = GetLastError();
        if (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS)
            warnings.push_back(
                std::format("SL091 default SandLoader.ini could not be created win32={} path={}; using defaults", error,
                            trace_path(ini)));
        return false;
    }
    auto text = default_ini();
    DWORD written = 0;
    auto ok =
        WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) && written == text.size();
    auto error = GetLastError();
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(ini.c_str());
        warnings.push_back(
            std::format("SL091 default SandLoader.ini could not be written win32={} path={}; using defaults", error,
                        trace_path(ini)));
    }
    return ok;
}
}  // namespace
std::optional<bool> parse_bool(std::wstring_view text) {
    text = trim(text);
    for (auto value : {L"1", L"true", L"yes", L"on"})
        if (same(text, value)) return true;
    for (auto value : {L"0", L"false", L"no", L"off"})
        if (same(text, value)) return false;
    return std::nullopt;
}
std::optional<LogLevel> parse_log_level(std::wstring_view text) {
    text = trim(text);
    if (same(text, L"info")) return LogLevel::info;
    if (same(text, L"debug")) return LogLevel::debug;
    return std::nullopt;
}
std::optional<std::wstring> read(const std::filesystem::path& ini, const wchar_t* section, const wchar_t* key) {
    wchar_t value[256]{};
    auto count = GetPrivateProfileStringW(section, key, L"", value, 256, ini.c_str());
    if (count >= 255) throw std::runtime_error(std::format("[{}] {} value is too long", narrow(section), narrow(key)));
    if (!count) return std::nullopt;
    return std::wstring(value, count);
}
bool has_key(const std::filesystem::path& ini, const wchar_t* section, const wchar_t* key) noexcept {
    // A one-character default distinguishes an absent key from an empty value.
    wchar_t value[2]{};
    return !(GetPrivateProfileStringW(section, key, L"\x1", value, 2, ini.c_str()) == 1 && value[0] == L'\x1');
}
bool read_bool(const std::filesystem::path& ini, bool Settings::* field) noexcept {
    const Settings defaults;
    const auto fallback = defaults.*field;
    try {
        std::error_code ec;
        auto absolute = std::filesystem::absolute(ini, ec);
        // Relative profile paths would search the Windows directory.
        if (ec || absolute.empty()) return fallback;
        for (const auto& entry : bool_keys)
            if (entry.field == field)
                if (auto text = read(absolute, entry.section, entry.key)) return parse_bool(*text).value_or(fallback);
    } catch (...) {}
    return fallback;
}
Loaded load(const std::filesystem::path& ini) noexcept {
    Loaded result;
    try {
        if (GetFileAttributesW(ini.c_str()) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND)
            result.created = create_default(ini, result.warnings);
        auto invalid = [&](const wchar_t* section, const wchar_t* key, std::wstring_view value,
                           std::string_view expected, std::string_view fallback) {
            result.warnings.push_back(std::format("SL090 SandLoader.ini [{}] {}={} is invalid (expected {}); using {}",
                                                  narrow(section), narrow(key), narrow(value), expected, fallback));
        };
        for (const auto& entry : bool_keys) try {
                auto& field = result.values.*entry.field;
                auto text = read(ini, entry.section, entry.key);
                if (!text) continue;
                if (auto value = parse_bool(*text))
                    field = *value;
                else
                    invalid(entry.section, entry.key, *text, "1/0, true/false, yes/no or on/off", field ? "1" : "0");
            } catch (const std::exception& e) {
                result.warnings.push_back(std::format("SL090 SandLoader.ini {}; using the default", e.what()));
            }
        try {
            if (auto text = read(ini, L"Log", L"Level")) {
                if (auto value = parse_log_level(*text))
                    result.values.log_level = *value;
                else
                    invalid(L"Log", L"Level", *text, "info or debug", "info");
            }
        } catch (const std::exception& e) {
            result.warnings.push_back(std::format("SL090 SandLoader.ini {}; using the default", e.what()));
        }
    } catch (...) { result.warnings.push_back("SL090 SandLoader.ini could not be read; using defaults"); }
    return result;
}
std::string describe(const Settings& settings) {
    std::string text;
    for (const auto& entry : bool_keys) text += std::format("{}={} ", narrow(entry.key), settings.*entry.field ? 1 : 0);
    text += std::format("Log={}", settings.log_level == LogLevel::debug ? "debug" : "info");
    return text;
}
std::string_view default_ini() noexcept { return {embedded_ini, sizeof(embedded_ini)}; }
}  // namespace sandloader::settings
