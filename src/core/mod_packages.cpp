#include "sandloader/layout.hpp"
#include "sandloader/live_interiors.hpp"
#include "sandloader/live_change_sets.hpp"
#include "sandloader/loader.hpp"
#include "sandloader/loose_dlc.hpp"
#include "sandloader/package_state.hpp"
#include "sandloader/raw_io.hpp"
#include "sandloader/settings.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <charconv>
#include <fstream>
#include <map>
#include <set>

namespace sandloader {
namespace {
bool reparse(const fs::path& path) {
    auto attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}
std::string field(const nlohmann::json& object, const char* key, std::size_t limit = 256) {
    if (!object.contains(key)) return {};
    if (!object[key].is_string()) throw std::runtime_error(std::string(key) + " must be a string");
    auto value = object[key].get<std::string>();
    if (value.size() > limit || value.find('\0') != std::string::npos)
        throw std::runtime_error(std::string(key) + " is too long or contains NUL");
    return value;
}
int setting(const fs::path& config, const ModPackage& mod, const wchar_t* key, int fallback) {
    auto section = L"Mod:" + mod.root.filename().wstring();
    wchar_t value[64]{};
    auto count = GetPrivateProfileStringW(section.c_str(), key, L"", value, 64, config.c_str());
    if (!count) return fallback;
    std::string number;
    for (unsigned i = 0; i < count; ++i) {
        if (value[i] > 127) throw std::runtime_error("Priority must be a decimal integer");
        number += static_cast<char>(value[i]);
    }
    int result = 0;
    auto parsed = std::from_chars(number.data(), number.data() + number.size(), result);
    if (count == 63 || parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size())
        throw std::runtime_error("Priority must be a decimal integer");
    return result;
}
// Same strict switch syntax as the loader settings; an invalid value disables the package (see metadata's caller).
bool flag(const fs::path& config, const ModPackage& mod, const wchar_t* key, bool fallback) {
    auto section = L"Mod:" + mod.root.filename().wstring();
    auto text = settings::read(config, section.c_str(), key);
    if (!text) return fallback;
    if (auto value = settings::parse_bool(*text)) return *value;
    throw std::runtime_error(trace_path(key) + " must be 1/0, true/false, yes/no or on/off");
}
void metadata(ModPackage& mod, const fs::path& config, std::vector<std::string>& diagnostics) {
    auto path = mod.root / "mod.json";
    if (reparse(path) || fs::file_size(path) > 1024 * 1024)
        throw std::runtime_error("mod.json is a link or exceeds 1 MiB");
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot read mod.json");
    auto json = nlohmann::json::parse(file, [](int depth, nlohmann::json::parse_event_t, nlohmann::json&) {
        if (depth > 32) throw std::runtime_error("mod.json nesting exceeds 32");
        return true;
    });
    if (!json.is_object()) throw std::runtime_error("mod.json must be an object");
    if (json.contains("schemaVersion") && (!json["schemaVersion"].is_number_integer() || json["schemaVersion"] != 1))
        throw std::runtime_error("unsupported schemaVersion (expected 1)");
    auto name = field(json, "name");
    if (!name.empty()) mod.name = std::move(name);
    mod.version = field(json, "version");
    mod.author = field(json, "author");
    mod.description = field(json, "description", 16384);
    if (json.contains("types")) {
        if (!json["types"].is_array() || json["types"].size() > 32)
            throw std::runtime_error("types must be an array of at most 32 strings");
        for (const auto& type : json["types"]) {
            if (!type.is_string()) throw std::runtime_error("types must contain strings");
            auto value = type.get<std::string>();
            if (value.empty() || value.size() > 64 || value.find('\0') != std::string::npos)
                throw std::runtime_error("invalid mod type");
            if (std::find(mod.types.begin(), mod.types.end(), value) == mod.types.end())
                mod.types.push_back(std::move(value));
        }
    }
    auto image = field(json, "image", 1024);
    if (!image.empty()) {
        try {
            auto relative = fs::path(std::u8string(image.begin(), image.end()));
            if (relative.is_absolute() || relative.has_root_name() || relative.has_root_directory() ||
                image.find(':') != std::string::npos)
                throw std::runtime_error("image must be a relative resources/ path");
            for (const auto& part : relative)
                if (part == "..") throw std::runtime_error("image cannot contain ..");
            if (lower_ascii(trace_path(*relative.begin())) != "resources")
                throw std::runtime_error("image must be inside resources/");
            auto resolved = fs::weakly_canonical(mod.root / relative);
            auto inside = resolved.lexically_relative(fs::weakly_canonical(mod.root));
            if (inside.empty() || *inside.begin() == ".." || !fs::is_regular_file(resolved))
                throw std::runtime_error("image is missing or outside the package");
            mod.image = resolved;
        } catch (const std::exception& e) {
            diagnostics.push_back(mod.id + ": " + e.what() + "; using placeholder image");
        }
    }
    if (mod.id.find_first_of("[]\r\n") != std::string::npos)
        throw std::runtime_error("folder name cannot contain INI section delimiters");
    mod.enabled = flag(config, mod, L"Enabled", true);
    mod.priority = setting(config, mod, L"Priority", 100);
}
bool scan(const fs::path& root, const ModPackage* package, const std::set<fs::path>& excluded,
          std::vector<Override>& records, std::vector<std::string>& diagnostics) {
    bool complete = true;
    std::error_code ec;
    fs::recursive_directory_iterator it(root, ec), end;
    while (!ec && it != end) {
        auto relative = it->path().lexically_relative(root);
        auto key = normalize(trace_path(relative));
        if (excluded.contains(it->path()) || (package && (key == "resources" || key == "mod.json"))) {
            it.disable_recursion_pending();
        } else if (reparse(it->path())) {
            it.disable_recursion_pending();
            complete = false;
            diagnostics.push_back(trace_path(it->path()) + ": link/reparse point skipped");
        } else if (it->is_regular_file(ec)) {
            auto mod = classify(it->path(), trace_path(relative));
            if (package) {
                mod.mod_id = package->id;
                mod.priority = package->priority;
            }
            records.push_back(std::move(mod));
        }
        if (!ec) it.increment(ec);
    }
    if (ec) diagnostics.push_back(trace_path(root) + ": scan incomplete: " + ec.message());
    return complete && !ec;
}
bool before(const Override& a, const Override& b) {
    if (a.priority != b.priority) return a.priority < b.priority;
    auto left = lower_ascii(a.mod_id), right = lower_ascii(b.mod_id);
    if (left != right) return left < right;
    return trace_path(a.disk_path) < trace_path(b.disk_path);
}
std::string owner(const Override& mod) { return mod.mod_id.empty() ? "Loose files" : mod.mod_id; }
}  // namespace
std::vector<Override> resolve_overrides(std::vector<Override> records, std::vector<std::string>* conflicts) {
    std::sort(records.begin(), records.end(), before);
    std::map<std::string, std::size_t> winners;
    for (std::size_t i = 0; i < records.size(); ++i) {
        const auto& mod = records[i];
        auto [entry, inserted] = winners.emplace(mod.relative_path, i);
        if (!inserted) {
            const auto& loser = records[entry->second];
            if (conflicts)
                conflicts->push_back(std::format("path={} winner={} priority={} loser={} priority={}",
                                                 mod.relative_path, owner(mod), mod.priority, owner(loser),
                                                 loser.priority));
            entry->second = i;
        }
    }
    std::vector<bool> selected(records.size(), false);
    for (const auto& [path, index] : winners) {
        selected[index] = true;
        for (auto slash = path.find('/'); slash != std::string::npos; slash = path.find('/', slash + 1)) {
            auto ancestor = winners.find(path.substr(0, slash));
            if (ancestor == winners.end() || ancestor->second <= index) continue;
            const auto& whole = records[ancestor->second];
            if (whole.archive_path.empty() || !whole.inner_path.empty()) continue;
            selected[index] = false;
            if (conflicts)
                conflicts->push_back(std::format("path={} winner={} priority={} whole_archive={} loser={} priority={}",
                                                 path, owner(whole), whole.priority, whole.relative_path,
                                                 owner(records[index]), records[index].priority));
            break;
        }
    }
    std::vector<Override> result;
    for (std::size_t i = 0; i < records.size(); ++i)
        if (selected[i]) result.push_back(std::move(records[i]));
    return result;
}
Discovery resolve_package_state(Discovery result) {
    result.overrides.clear();
    result.redirects.clear();
    result.watched.clear();
    result.dlc_packs.clear();
    result.conflicts.clear();
    result.loose_dlc.clear();
    result.suppress_dlclist = false;
    result.suppress_gameconfig = false;
    std::vector<Override> records;
    for (const auto& file : result.candidates) {
        if (file.mod_id.empty()) {
            records.push_back(file);
            continue;
        }
        auto package = std::find_if(result.packages.begin(), result.packages.end(),
                                    [&](const auto& p) { return p.id == file.mod_id; });
        if (package == result.packages.end()) throw std::runtime_error("override owner missing from package snapshot");
        // Live-interior and live change-set packages are mounted in both states; their maps stay off while disabled.
        if (package->valid && (package->enabled || package->live_interior || package->live_change_set))
            records.push_back(file);
    }
    if (result.packages.empty()) {
        for (auto& record : records) add_override(result, std::move(record));
        collect_loose_dlc(result);
        return result;
    }
    for (auto& record : resolve_overrides(std::move(records), &result.conflicts))
        add_override(result, std::move(record));
    for (const auto& mod : result.overrides)
        if (!mod.archive_path.empty() && mod.inner_path.empty()) {
            auto chain = archive_segments(mod.archive_path);
            if (chain.size() > 1) {
                result.redirects.erase(mod.archive_path);
                if (std::find(result.watched.begin(), result.watched.end(), chain.front()) == result.watched.end())
                    result.watched.push_back(chain.front());
            }
        }
    // After whole-archive masking, so a higher-priority packed dlc.rpf hides the same unpacked pack.
    collect_loose_dlc(result);
    std::sort(result.dlc_packs.begin(), result.dlc_packs.end());
    result.dlc_packs.erase(std::unique(result.dlc_packs.begin(), result.dlc_packs.end()), result.dlc_packs.end());
    if (!result.dlc_packs.empty() && (!result.suppress_dlclist || !result.suppress_gameconfig) &&
        std::find(result.watched.begin(), result.watched.end(), "update/update.rpf") == result.watched.end())
        result.watched.push_back("update/update.rpf");
    return result;
}
Discovery discover(const fs::path& mods, const fs::path& config) {
    RawFileScope raw_io;
    Discovery result;
    std::error_code ec;
    result.game_root = layout::game_of_mods(fs::absolute(mods, ec));
    const auto ini = fs::absolute(config.empty() ? result.game_root / "SandLoader.ini" : config, ec);
    result.loose_dlc_enabled = settings::read_bool(ini, &settings::Settings::loose_dlc);
    ec.clear();
    if (!fs::exists(mods, ec)) {
        if (ec) result.diagnostics.push_back(trace_path(mods) + ": " + ec.message());
        return result;
    }
    std::set<fs::path> packages;
    fs::directory_iterator it(mods, ec), end;
    while (!ec && it != end) {
        if (it->is_directory(ec) && !reparse(it->path())) {
            std::error_code manifest_error;
            auto manifest = fs::symlink_status(it->path() / "mod.json", manifest_error);
            if (manifest.type() != fs::file_type::not_found ||
                (manifest_error && manifest_error != std::errc::no_such_file_or_directory)) {
                packages.insert(it->path());
                ModPackage package;
                package.root = it->path();
                package.id = trace_path(it->path().filename());
                package.name = package.id;
                try {
                    metadata(package, ini, result.diagnostics);
                } catch (const std::exception& e) {
                    package.valid = false;
                    package.enabled = false;
                    result.diagnostics.push_back(package.id + ": package disabled: " + e.what());
                }
                result.packages.push_back(std::move(package));
            }
        }
        if (!ec) it.increment(ec);
    }
    if (ec) result.diagnostics.push_back("package discovery incomplete: " + ec.message());
    std::sort(result.packages.begin(), result.packages.end(),
              [](const auto& a, const auto& b) { return lower_ascii(a.id) < lower_ascii(b.id); });
    std::vector<Override> records;
    scan(mods, nullptr, packages, records, result.diagnostics);
    result.candidates = records;
    if (result.packages.empty()) {
        for (auto& record : records) add_override(result, std::move(record));
        collect_loose_dlc(result);
        return result;
    }
    for (auto& package : result.packages)
        if (package.valid) {
            std::vector<Override> files;
            package.scan_complete = scan(package.root, &package, {}, files, result.diagnostics);
            result.candidates.insert(result.candidates.end(), files.begin(), files.end());
        }
    live_interiors::apply(result);
    live_change_sets::apply(result);
    return resolve_package_state(std::move(result));
}
}  // namespace sandloader
namespace sandloader::layout {
namespace {
// Any regular file below directory; stops at the first one. Links are not followed.
bool has_files(const fs::path& directory) {
    std::error_code ec;
    if (!fs::is_directory(directory, ec)) return false;
    fs::recursive_directory_iterator it(directory, fs::directory_options::skip_permission_denied, ec), end;
    for (; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec)) return true;
    return false;
}
}  // namespace
fs::path game_of_mods(const fs::path& mods) {
    auto parent = mods.parent_path();
    return lower_ascii(trace_path(parent.filename())) == lower_ascii(trace_path(folder_name)) ? parent.parent_path()
                                                                                              : parent;
}
std::optional<fs::path> stranded_mods(const fs::path& game) {
    RawFileScope raw_io;
    auto old = old_mods(game);
    if (!has_files(old) || has_files(mods(game))) return std::nullopt;
    return old;
}
std::string stranded_mods_message(const fs::path& old) {
    return "mods found in the old location " + trace_path(old) +
           "; move them to SandLoader\\mods (the old folder is no longer read; "
           "ignore this if it is OpenIV's mods folder)";
}
}  // namespace sandloader::layout
