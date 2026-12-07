// SandLoaderCheck's single checks: executable version, conflict text, INI keys, conversion and deep entry resolution.
#include "check_tool_internal.hpp"
#include <windows.h>
#include "sandloader/convert.hpp"
#include "sandloader/rpf.hpp"
#include "sandloader/settings.hpp"
#include <algorithm>
#include <charconv>
#include <cstring>
#include <format>
#include <map>
#include <optional>

namespace check_tool_detail {
std::string file_version(const fs::path& path) {
    DWORD ignored = 0, size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    if (!size) return {};
    std::vector<std::uint8_t> data(size);
    VS_FIXEDFILEINFO* info = nullptr;
    UINT length = 0;
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data()) ||
        !VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &length) || !info)
        return {};
    return std::format("{}.{}.{}.{}", HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
                       HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS));
}
// Mirrors the CONFLICT text formats of resolve_overrides; the raw text is kept beside the parsed fields.
json parse_conflict(const std::string& text) {
    json c;
    c["text"] = text;
    auto field = [](std::string& rest, const char* key) -> std::optional<std::string> {
        auto at = rest.rfind(key);
        if (at == std::string::npos) return std::nullopt;
        auto value = rest.substr(at + std::strlen(key));
        rest.erase(at);
        return value;
    };
    auto number = [](const std::string& text_value) {
        int value = 0;
        auto r = std::from_chars(text_value.data(), text_value.data() + text_value.size(), value);
        return r.ec == std::errc{} && r.ptr == text_value.data() + text_value.size() ? std::optional<int>(value)
                                                                                     : std::nullopt;
    };
    std::string rest = text;
    auto loser_priority = field(rest, " priority="), loser = field(rest, " loser="),
         whole = field(rest, " whole_archive=");
    auto winner_priority = field(rest, " priority="), winner = field(rest, " winner=");
    if (!loser_priority || !loser || !winner_priority || !winner || !rest.starts_with("path=")) return c;
    auto lp = number(*loser_priority), wp = number(*winner_priority);
    if (!lp || !wp) return c;
    c["path"] = rest.substr(5);
    c["winner"] = *winner;
    c["winner_priority"] = *wp;
    c["loser"] = *loser;
    c["loser_priority"] = *lp;
    c["whole_archive"] = whole ? json(*whole) : json(nullptr);
    c["reason"] = *wp != *lp                                                            ? "priority"
                  : sandloader::lower_ascii(*winner) != sandloader::lower_ascii(*loser) ? "alphabetical"
                                                                                        : "scan order";
    return c;
}

// ---- INI ------------------------------------------------------------------------------------------------------
namespace {
std::vector<std::wstring> profile_list(const wchar_t* section, const fs::path& ini) {
    std::vector<wchar_t> buffer(1 << 16);
    auto count = section
                     ? GetPrivateProfileSectionW(section, buffer.data(), static_cast<DWORD>(buffer.size()), ini.c_str())
                     : GetPrivateProfileSectionNamesW(buffer.data(), static_cast<DWORD>(buffer.size()), ini.c_str());
    std::vector<std::wstring> result;
    for (std::size_t at = 0; at < count;) {
        std::wstring_view item(buffer.data() + at);
        if (item.empty()) break;
        result.emplace_back(item);
        at += item.size() + 1;
    }
    return result;
}
std::wstring trim(std::wstring_view text) {
    auto first = text.find_first_not_of(L" \t"), last = text.find_last_not_of(L" \t");
    return first == std::wstring_view::npos ? std::wstring{} : std::wstring(text.substr(first, last - first + 1));
}
// Keys the loader reads today. Other sections/keys are reported as notes, so newer settings do not fail the check.
// Global switches come from settings::bool_keys (lowercased), so new loader settings are known here automatically.
struct KnownKey {
    std::wstring section;
    std::wstring key;
    bool boolean;
};
std::wstring lower(std::wstring text) {
    if (!text.empty()) CharLowerBuffW(text.data(), static_cast<DWORD>(text.size()));
    return text;
}
const std::vector<KnownKey> known_keys = [] {
    std::vector<KnownKey> keys;
    for (const auto& entry : sandloader::settings::bool_keys)
        keys.push_back({lower(entry.section), lower(entry.key), true});
    keys.insert(keys.end(), {{L"log", L"level", false}, {L"mod:", L"enabled", true}, {L"mod:", L"priority", false}});
    return keys;
}();
}  // namespace
json check_ini(const fs::path& ini, const sandloader::Discovery& discovery, Report& r) {
    json problems = json::array(), mod_sections = json::array();
    auto add = [&](const std::string& level, const std::string& section, const std::string& text) {
        problems.push_back({{"level", level}, {"section", section}, {"message", text}});
        (level == "warning" ? r.warnings : r.notes)
            .push_back(trace_path(ini.filename()) + " [" + section + "]: " + text);
    };
    for (const auto& section : profile_list(nullptr, ini)) {
        auto key_section = lower(section);
        const bool mod = key_section.starts_with(L"mod:");
        auto family = mod ? std::wstring(L"mod:") : key_section;
        auto name = utf8(section);
        if (mod) {
            auto folder = utf8(section.substr(4));
            mod_sections.push_back(folder);
            if (std::none_of(discovery.packages.begin(), discovery.packages.end(), [&](const auto& p) {
                    return sandloader::lower_ascii(p.id) == sandloader::lower_ascii(folder);
                }))
                add("warning", name,
                    "no package folder SandLoader\\mods\\" + folder +
                        " (with mod.json) matches this section; its settings are unused");
        } else if (std::none_of(known_keys.begin(), known_keys.end(),
                                [&](const auto& k) { return family == k.section; })) {
            add("note", name, "section is not read by this SandLoader version");
            continue;
        }
        for (const auto& line : profile_list(section.c_str(), ini)) {
            auto equals = line.find(L'=');
            auto key = trim(std::wstring_view(line).substr(0, equals)),
                 value =
                     equals == std::wstring::npos ? std::wstring{} : trim(std::wstring_view(line).substr(equals + 1));
            auto known = std::find_if(known_keys.begin(), known_keys.end(),
                                      [&](const auto& k) { return family == k.section && lower(key) == k.key; });
            if (mod && lower(key) == lower(sandloader::settings::obsolete_mod_key)) {
                add("note", name,
                    utf8(key) + " is no longer used and is ignored; the package's visualsettings.dat follows Enabled");
                continue;
            }
            if (known == known_keys.end()) {
                add(mod ? "warning" : "note", name,
                    "unknown key " + utf8(key) + (mod ? " (expected Enabled or Priority)" : ""));
                continue;
            }
            // Package keys are validated by discovery itself (reported as package problems); check the global ones here.
            if (!mod && known->boolean && !sandloader::settings::parse_bool(value))
                add("warning", name, utf8(key) + "=" + utf8(value) + " must be 1/0, true/false, yes/no or on/off");
            else if (!mod && known->key == L"level" && !sandloader::settings::parse_log_level(value))
                add("warning", name, utf8(key) + "=" + utf8(value) + " must be info or debug");
        }
    }
    return {{"problems", problems}, {"mod_sections", mod_sections}};
}

// ---- Legacy asset conversion ---------------------------------------------------------------------------------------
// Mod files the Enhanced build would hand to SandLoaderConvert.dll (convert.hpp conversion_candidate), by extension.
// Collisions, maps, navmeshes and paths (usable_unconverted) are counted apart: without the bridge they are used as they are.
json conversion_report(const sandloader::Discovery& discovery, bool enhanced, const sandloader::ConvertOptions& options,
                       Report& r) {
    std::map<std::string, std::size_t> kinds;
    std::size_t candidates = 0, unconverted_use = 0;
    auto consider = [&](const sandloader::Override& file) {
        auto extension = sandloader::normalize(trace_path(fs::path(file.relative_path).extension()));
        if (!sandloader::convert_kind(extension)) return;
        try {
            sandloader::ArchiveFile input(file.disk_path);
            if (input.size() < 16 || !sandloader::conversion_candidate(extension, input.read(0, 16), enhanced)) return;
        } catch (const std::exception&) { return; }
        ++kinds[extension.substr(1)];
        ++candidates;
        if (sandloader::usable_unconverted(extension)) ++unconverted_use;
    };
    for (const auto& file : discovery.overrides)
        if (!file.archive_path.empty() && !file.inner_path.empty()) consider(file);
    for (const auto& pack : discovery.loose_dlc)
        if (pack.skipped.empty())
            for (const auto& file : pack.files) consider(file);
    const bool present = regular(options.library);
    json c;
    c["enabled"] = options.enabled;
    c["bridge"] = trace_path(options.library);
    c["bridge_present"] = present;
    c["candidates"] = candidates;
    c["by_kind"] = kinds;
    c["used_as_is_without_bridge"] = unconverted_use;
    if (!enhanced || !candidates) return c;
    // YCD, YBN, YMAP, YTYP, YNV and YND share their version with Enhanced; the bridge decides, so those are only "checked".
    std::string list, strict_list, kept_list;
    for (const auto& [kind, count] : kinds) {
        list += std::format("{}{} {}", list.empty() ? "" : ", ", kind, count);
        auto& part = sandloader::usable_unconverted("." + kind) ? kept_list : strict_list;
        part += std::format("{}{} {}", part.empty() ? "" : ", ", kind, count);
    }
    const auto strict = candidates - unconverted_use;
    const std::string why = !options.enabled
                                ? std::string("[Loader] ConvertLegacyAssets=0")
                                : trace_path(options.library.filename()) + " is not installed in the SandLoader folder";
    if (!options.enabled || !present) {
        if (strict)
            r.warnings.push_back(std::format("{} Legacy resource(s) need conversion ({}) but {}; they are skipped",
                                             strict, strict_list, why));
        if (unconverted_use)
            r.warnings.push_back(
                std::format("{} collision/map/navmesh/path file(s) ({}) cannot be checked or converted because {}; "
                            "they are used as they are (Legacy ones may not work on Enhanced)",
                            unconverted_use, kept_list, why));
    } else
        r.notes.push_back(std::format("{} resource(s) go through Legacy -> Enhanced conversion ({}); the first launch "
                                      "converts them, later launches reuse the cache",
                                      candidates, list));
    if (kinds.contains("ypt"))
        r.warnings.push_back(std::format(
            "{} Legacy YPT (particle) file(s) cannot be converted (FiveFury.NET has no YPT support); they are skipped",
            kinds["ypt"]));
    return c;
}

// ---- deep entry resolution -------------------------------------------------------------------------------------
namespace {
const sandloader::Override* whole_override(const sandloader::Discovery& d, const std::string& archive) {
    auto found = std::find_if(d.overrides.begin(), d.overrides.end(),
                              [&](const auto& o) { return o.archive_path == archive && o.inner_path.empty(); });
    return found == d.overrides.end() ? nullptr : &*found;
}
}  // namespace
json resolve_entry(const fs::path& game, const sandloader::Discovery& d, const sandloader::Override& o,
                   const sandloader::Crypto* crypto, Report& r) {
    json e;
    e["path"] = o.relative_path;
    e["mod"] = o.mod_id.empty() ? json(nullptr) : json(o.mod_id);
    auto fail = [&](const std::string& text) {
        e["status"] = "unresolved";
        e["problem"] = text;
        r.errors.push_back(o.relative_path + ": " + text);
        return e;
    };
    if (o.archive_path.empty()) {
        e["status"] = "ignored";
        e["detail"] = "not inside an .rpf path; SandLoader does not use it";
        r.notes.push_back(o.relative_path + ": not inside an .rpf path; ignored");
        return e;
    }
    auto chain = sandloader::archive_segments(o.archive_path);
    if (o.inner_path.empty()) {
        e["status"] =
            regular(game / fs::path(o.archive_path)) || chain.size() > 1 ? "replaces archive" : "adds archive";
        return e;
    }
    if (!crypto) {
        e["status"] = "unchecked";
        e["detail"] = "crypto material unavailable";
        return e;
    }
    fs::path base = game / fs::path(chain.front());
    if (auto whole = whole_override(d, chain.front())) base = whole->disk_path;
    if (!regular(base)) return fail("archive not found: " + chain.front());
    try {
        sandloader::ArchiveFile file(base);
        auto toc = sandloader::read_toc(file, 0, crypto);
        std::uint64_t offset = 0;
        std::string prefix = chain.front();
        for (std::size_t i = 1; i < chain.size(); ++i) {
            prefix += "/" + chain[i];
            if (whole_override(d, prefix)) {
                e["status"] = "inside replaced archive";
                e["detail"] = "nested archive " + prefix + " is replaced whole by a package";
                return e;
            }
            auto index = toc.find(chain[i]);
            if (!index) return fail("nested archive not found: " + prefix);
            const auto entry = toc.entries[*index];
            if (entry.kind != sandloader::EntryKind::binary || entry.stored)
                return fail("nested archive is not an uncompressed binary entry: " + prefix);
            offset += entry.offset();
            toc = sandloader::read_toc(file, offset, crypto, toc.name(*index), entry.length());
        }
        if (auto index = toc.find(o.inner_path)) {
            const auto& entry = toc.entries[*index];
            if (entry.kind == sandloader::EntryKind::directory)
                return fail("target is a directory inside " + o.archive_path);
            e["status"] = "replaces";
            e["entry_kind"] = entry.kind == sandloader::EntryKind::resource ? "resource" : "binary";
            e["encrypted"] = entry.encrypted == 1;
            return e;
        }
        auto slash = o.inner_path.rfind('/');
        auto parent = slash == std::string::npos ? std::string{} : o.inner_path.substr(0, slash);
        auto parent_index = toc.find(parent);
        if (parent_index && toc.entries[*parent_index].kind == sandloader::EntryKind::directory) {
            e["status"] = "adds";
            return e;
        }
        if (!d.packages.empty()) {
            e["status"] = "adds";
            e["detail"] = "missing parent folders are created";
            return e;
        }
        return fail("parent folder " + (parent.empty() ? std::string("/") : parent) + " not found inside " +
                    o.archive_path + " (loose-file mode cannot create folders)");
    } catch (const std::exception& ex) { return fail(std::string("cannot read archive: ") + ex.what()); }
}
}  // namespace check_tool_detail
