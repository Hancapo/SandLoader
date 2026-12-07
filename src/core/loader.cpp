#include "sandloader/loader.hpp"
#include <windows.h>
#include <algorithm>
#include <charconv>
#include <limits>
#include <stdexcept>

namespace sandloader {
namespace {
char lower_byte(unsigned char ch) {
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    return static_cast<char>(ch);
}
char path_byte(unsigned char ch) { return ch == '\\' ? '/' : lower_byte(ch); }
bool path_suffix(std::string_view path, std::string_view suffix) {
    return path.ends_with(suffix) && (path.size() == suffix.size() || path[path.size() - suffix.size() - 1] == '/');
}
}  // namespace
std::string lower_ascii(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (unsigned char ch : text) result += lower_byte(ch);
    return result;
}
bool detect_enhanced(const fs::path& game_root, std::string_view executable_name) {
    auto name = lower_ascii(executable_name);
    auto file = [&](const wchar_t* leaf) {
        return (GetFileAttributesW((game_root / leaf).c_str()) & FILE_ATTRIBUTE_DIRECTORY) == 0;
    };
    if (name.find("enhanced") != std::string::npos || file(L"rpf.cache")) return true;
    if (name == "gta5.exe") return false;
    return file(L"GTA5_Enhanced.exe");
}
std::string normalize_hook_path(std::string_view path) {
    std::string result;
    result.reserve(path.size());
    for (unsigned char ch : path) result += path_byte(ch);
    return result;
}
std::string normalize(std::string_view path) {
    std::string result;
    for (unsigned char byte : path) {
        auto ch = path_byte(byte);
        if (ch == '/' && (result.empty() || result.back() == '/')) continue;
        result += ch;
    }
    if (!result.empty() && result.back() == '/') result.pop_back();
    return result;
}

Override classify(fs::path disk_path, std::string relative_path) {
    auto path = normalize(relative_path);
    auto first_end = path.find('/');
    auto first = path.substr(0, first_end);
    if (first.find("--") != std::string::npos) {
        std::string expanded;
        std::size_t pos = 0;
        bool valid = true;
        while (true) {
            auto end = first.find("--", pos);
            auto part = first.substr(pos, end == std::string::npos ? end : end - pos);
            if (part.empty()) {
                valid = false;
                break;
            }
            if (!expanded.empty()) expanded += '/';
            expanded += part;
            if (end == std::string::npos) break;
            pos = end + 2;
        }
        if (valid) path = expanded + (first_end == std::string::npos ? "" : path.substr(first_end));
    }
    Override result{std::move(disk_path), path, {}, path, std::nullopt};
    for (std::size_t begin = 0; begin < path.size();) {
        auto end = path.find('/', begin);
        if (end == std::string::npos) end = path.size();
        if (std::string_view(path).substr(begin, end - begin).ends_with(".rpf")) {
            result.archive_path = path.substr(0, end);
            result.inner_path = end == path.size() ? "" : path.substr(end + 1);
        }
        begin = end + 1;
    }
    return result;
}

std::vector<std::string> archive_segments(std::string_view archive) {
    std::vector<std::string> result;
    std::size_t start = 0;
    while (start < archive.size()) {
        auto end = archive.find(".rpf", start);
        if (end == std::string_view::npos) break;
        end += 4;
        result.emplace_back(archive.substr(start, end - start));
        start = end + (end < archive.size() && archive[end] == '/');
    }
    if (result.empty()) result.emplace_back(archive);
    return result;
}

void add_override(Discovery& d, Override value) {
    if (!value.archive_path.empty()) {
        auto outer = archive_segments(value.archive_path).front();
        if (value.inner_path.empty()) {
            d.redirects[value.archive_path] = value.disk_path;
            if (auto pack = dlc_pack_candidate(value.archive_path)) d.dlc_packs.push_back(std::move(*pack));
        } else {
            if (std::find(d.watched.begin(), d.watched.end(), outer) == d.watched.end()) d.watched.push_back(outer);
            if (outer == "update/update.rpf") {
                d.suppress_dlclist |= value.inner_path == "common/data/dlclist.xml";
                d.suppress_gameconfig |= value.inner_path == "common/data/gameconfig.xml";
            }
        }
    }
    d.overrides.push_back(std::move(value));
}

std::optional<std::string> dlc_pack_candidate(std::string_view archive_path) {
    auto start = archive_path.find("dlcpacks/");
    if (start == std::string_view::npos) return std::nullopt;
    start += 9;
    auto end = archive_path.find('/', start);
    if (end == std::string_view::npos) return std::nullopt;
    return std::string(archive_path.substr(start, end - start));
}

const LooseDlcPack* loose_dlc_for(const Discovery& d, std::string_view path, bool worker) {
    if (worker || path.find("/game/") != std::string_view::npos) return nullptr;
    for (const auto& pack : d.loose_dlc)
        if (pack.skipped.empty() && path_suffix(path, pack.archive_path)) return &pack;
    return nullptr;
}

const fs::path* redirect_for(const Discovery& d, std::string_view path, bool worker, const std::string** matched) {
    if (worker || path.find("/game/") != std::string_view::npos) return nullptr;
    if (!d.packages.empty()) {
        const fs::path* result = nullptr;
        std::size_t length = 0;
        for (const auto& [suffix, destination] : d.redirects) {
            if (suffix.size() > length && path_suffix(path, suffix)) {
                result = &destination;
                length = suffix.size();
                if (matched) *matched = &suffix;
            }
        }
        return result;
    }
    for (const auto& [suffix, destination] : d.redirects)
        if (path.ends_with(suffix)) {
            if (matched) *matched = &suffix;
            return &destination;
        }
    return nullptr;
}

std::optional<std::string> watched_for(const Discovery& d, std::string_view path) {
    if (!d.packages.empty()) {
        const std::string* result = nullptr;
        for (const auto& watched : d.watched)
            if ((!result || watched.size() > result->size()) && path_suffix(path, watched)) result = &watched;
        return result ? std::optional<std::string>(*result) : std::nullopt;
    }
    for (const auto& watched : d.watched)
        if (path.ends_with(watched)) return watched;
    return std::nullopt;
}

std::size_t overlay_read(const ArchivePatch& p, std::uint64_t offset, std::span<std::uint8_t> buffer,
                         std::size_t physical_count, const Trace& applied_source, bool respect_full_read) {
    if (physical_count > buffer.size()) throw std::invalid_argument("read count exceeds buffer");
    if (buffer.size() > UINT64_MAX - offset) throw std::overflow_error("read range overflow");
    auto count = physical_count;
    auto end = offset + buffer.size();
    if (p.virtual_size && p.original_size && end > p.original_size && offset < p.virtual_size) {
        count =
            std::max(count, static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), p.virtual_size - offset)));
        std::fill(buffer.begin() + physical_count, buffer.begin() + count, std::uint8_t{0});
    }
    for (const auto& patch : p.spans) {
        if (respect_full_read && patch.require_full_read && p.virtual_size - 1 >= buffer.size()) continue;
        if (patch.bytes.size() > UINT64_MAX - patch.offset) throw std::overflow_error("patch range overflow");
        auto lo = std::max(offset, patch.offset), hi = std::min(end, patch.offset + patch.bytes.size());
        if (hi <= lo) continue;
        std::copy_n(patch.bytes.begin() + (lo - patch.offset), hi - lo, buffer.begin() + (lo - offset));
        if (!patch.source_path.empty()) applied_source("{}", patch.source_path);
        for (const auto& source : patch.sources) {
            if (source.offset > patch.bytes.size() || source.length > patch.bytes.size() - source.offset) continue;
            auto begin = patch.offset + source.offset;
            if (std::max(lo, begin) < std::min(hi, begin + source.length)) applied_source("{}", source.path);
        }
        count = std::max(count, static_cast<std::size_t>(hi - offset));
    }
    return count;
}

std::string merge_dlc(std::string stock, const std::vector<std::string>& packs, const Trace& trace) {
    std::string rows;
    auto registered = normalize_hook_path(stock);
    for (const auto& pack : packs) {
        auto uri = "dlcpacks:/" + pack + "/";
        auto key = normalize_hook_path(uri);
        if (registered.find(key) != std::string::npos) {
            trace.debug("XML DLC already_registered uri={}", uri);
            continue;
        }
        rows += "\t\t<Item>" + uri + "</Item>\r\n";
        registered += '\n' + key;
        trace.debug("XML DLC added uri={}", uri);
    }
    if (rows.empty()) return stock;
    auto close = stock.find("</Paths>");
    if (close == std::string::npos) throw std::runtime_error("dlclist.xml missing </Paths>");
    auto newline = stock.rfind('\n', close);
    stock.insert(newline == std::string::npos ? close : newline + 1, rows);
    return stock;
}

bool raise_minimum(std::string& xml, std::string_view anchor, std::string_view prefix, int minimum) {
    auto start = xml.find(anchor);
    if (start == std::string::npos) return false;
    start = xml.find(prefix, start);
    if (start == std::string::npos) return false;
    start += prefix.size();
    auto end = start;
    while (end < xml.size() && xml[end] >= '0' && xml[end] <= '9') ++end;
    int value = 0;
    auto parsed = std::from_chars(xml.data() + start, xml.data() + end, value);
    if (parsed.ec != std::errc{} || value >= minimum) return false;
    xml.replace(start, end - start, std::to_string(minimum));
    return true;
}

bool raise_by(std::string& xml, std::string_view anchor, std::string_view prefix, int extra) {
    auto start = xml.find(anchor);
    if (start == std::string::npos) return false;
    start = xml.find(prefix, start);
    if (start == std::string::npos) return false;
    start += prefix.size();
    auto end = start;
    while (end < xml.size() && xml[end] >= '0' && xml[end] <= '9') ++end;
    int value = 0;
    auto parsed = std::from_chars(xml.data() + start, xml.data() + end, value);
    if (parsed.ec != std::errc{} || parsed.ptr == xml.data() + start || extra < 0 ||
        value > std::numeric_limits<int>::max() - extra)
        return false;
    xml.replace(start, end - start, std::to_string(value + extra));
    return true;
}
std::string patch_gameconfig(std::string xml, int interior_proxies) {
    // The InteriorProxy pool (0xC4D0A0) is sized from gameconfig.xml and a full pool crashes proxy creation.
    if (interior_proxies > 0)
        raise_by(xml, "<PoolName>InteriorProxy</PoolName>", "<PoolSize value=\"", interior_proxies);
    for (auto [pool, minimum] : {std::pair{"FragmentStore", 65000},
                                 {"DrawableStore", 110000},
                                 {"TxdStore", 110000},
                                 {"DwdStore", 30000},
                                 {"MetaDataStore", 6000},
                                 {"ModelBvhDictionaryStore", 24000}})
        raise_minimum(xml, std::string("<PoolName>") + pool + "</PoolName>", "<PoolSize value=\"", minimum);
    for (auto [name, minimum] : {std::pair{"MaxVehicleModelInfos", 700}, {"MaxExtraVehicleModelInfos", 1400}}) {
        auto anchor = std::string("<") + name + " value=\"";
        raise_minimum(xml, anchor, anchor, minimum);
    }
    return xml;
}
}  // namespace sandloader
