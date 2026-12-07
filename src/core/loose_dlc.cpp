#include "loose_dlc_internal.hpp"
#include "sandloader/convert.hpp"
#include "sandloader/map_data.hpp"
#include <algorithm>
#include <fstream>
#include <map>

namespace sandloader {
using namespace loose_dlc_detail;
namespace {
constexpr std::uint64_t xml_limit = 4 * 1024 * 1024;

std::string inner_of(const LooseDlcPack& pack, const Override& file) {
    return file.relative_path.substr(pack.archive_path.size() + 1);
}

Node tree(const LooseDlcPack& pack) {
    Node root;
    root.kind = Node::Kind::archive;
    for (const auto& file : pack.files) {
        auto inner = inner_of(pack, file);
        Node* current = &root;
        unsigned depth = 0;
        for (std::size_t begin = 0;;) {
            auto end = inner.find('/', begin);
            const bool last = end == std::string::npos;
            auto name = inner.substr(begin, last ? std::string::npos : end - begin);
            auto walked = inner.substr(0, last ? std::string::npos : end);
            auto kind = last ? Node::Kind::file : name.ends_with(".rpf") ? Node::Kind::archive : Node::Kind::directory;
            auto [found, inserted] = current->index.try_emplace(name, current->children.size());
            if (inserted) {
                Node child;
                child.name = name;
                child.kind = kind;
                current->children.push_back(std::move(child));
            }
            auto& child = current->children[found->second];
            if (!inserted && child.kind != kind) {
                if (child.kind == Node::Kind::archive || kind == Node::Kind::archive)
                    throw std::runtime_error("mixes a packed and an unpacked " + walked);
                throw std::runtime_error(walked + " is both a file and a folder");
            }
            // Loose-only discovery keeps duplicate aliases; the later record wins, as for whole redirects.
            if (last) {
                child.file = &file;
                break;
            }
            if (kind == Node::Kind::archive && ++depth > max_nesting)
                throw std::runtime_error("archive nesting exceeds 32 levels: " + walked);
            current = &child;
            begin = end + 1;
        }
    }
    return root;
}
const Node* find(const Node& root, std::string_view path) {
    const Node* current = &root;
    for (std::size_t begin = 0; begin <= path.size();) {
        auto end = path.find('/', begin);
        if (end == std::string_view::npos) end = path.size();
        auto found = current->index.find(std::string(path.substr(begin, end - begin)));
        if (found == current->index.end()) return nullptr;
        current = &current->children[found->second];
        begin = end + 1;
    }
    return current;
}

std::optional<std::string> small_text(const fs::path& path) {
    std::error_code ec;
    auto size = fs::file_size(path, ec);
    if (ec || size > xml_limit) return std::nullopt;
    std::ifstream input(path, std::ios::binary);
    std::string text(static_cast<std::size_t>(size), '\0');
    if (!input.read(text.data(), static_cast<std::streamsize>(text.size()))) return std::nullopt;
    return text;
}
std::string trim(std::string_view text) {
    auto first = text.find_first_not_of(" \t\r\n"), last = text.find_last_not_of(" \t\r\n");
    return first == std::string_view::npos ? std::string{} : std::string(text.substr(first, last - first + 1));
}
// Text of the first <tag>...</tag> at or after from and before limit.
std::optional<std::string> element(std::string_view xml, std::string_view tag, std::size_t from = 0,
                                   std::size_t limit = std::string_view::npos) {
    auto open = "<" + std::string(tag) + ">", close = "</" + std::string(tag) + ">";
    auto start = xml.find(open, from);
    if (start == std::string_view::npos || start >= limit) return std::nullopt;
    start += open.size();
    auto end = xml.find(close, start);
    if (end == std::string_view::npos) return std::nullopt;
    return trim(xml.substr(start, end - start));
}
// Text checks only: the game parses these files itself. Findings are warnings; the pack is still built.
std::vector<std::string> sanity(const LooseDlcPack& pack, const Node& root) {
    std::vector<std::string> warnings;
    if (!pack.archive_path.ends_with("/dlc.rpf")) return warnings;
    auto member = [&](std::string_view name) -> const Override* {
        auto node = find(root, name);
        return node && node->kind == Node::Kind::file ? node->file : nullptr;
    };
    auto setup = member("setup2.xml"), content = member("content.xml");
    if (!setup) warnings.push_back("setup2.xml is missing at the pack root; the game cannot mount the pack");
    if (!content) warnings.push_back("content.xml is missing at the pack root");
    std::string device;
    if (setup)
        if (auto text = small_text(setup->disk_path)) device = lower_ascii(element(*text, "deviceName").value_or(""));
    if (!content) return warnings;
    auto text = small_text(content->disk_path);
    if (!text) {
        warnings.push_back("content.xml could not be read (or exceeds 4 MiB); its RPF_FILE entries were not checked");
        return warnings;
    }
    for (std::size_t at = text->find("<filename>"); at != std::string::npos; at = text->find("<filename>", at + 1)) {
        auto next = text->find("<filename>", at + 1);
        auto name = element(*text, "filename", at), type = element(*text, "fileType", at, next);
        if (!name || type != "RPF_FILE") continue;
        auto separator = name->find(":/");
        if (separator == std::string::npos) continue;
        auto prefix = lower_ascii(name->substr(0, separator));
        // Only paths on this pack's own devices (dlc_name:/, dlc_nameCRC:/) are inside dlc.rpf.
        if (!device.empty() && !prefix.starts_with(device)) continue;
        auto path = normalize(name->substr(separator + 2));
        for (auto platform = path.find("%platform%"); platform != std::string::npos; platform = path.find("%platform%"))
            path.replace(platform, 10, "x64");
        auto node = find(root, path);
        if (!node || (node->kind != Node::Kind::archive && !(node->kind == Node::Kind::file && path.ends_with(".rpf"))))
            warnings.push_back("content.xml RPF_FILE " + *name + " is not in the pack (expected a " + path +
                               " folder or file)");
    }
    return warnings;
}
std::string layout_problem(const LooseDlcPack& pack) {
    if (pack.pack.find_first_of("<>&\"' \t") != std::string::npos)
        return "pack folder name cannot be written into dlclist.xml";
    try {
        tree(pack);
    } catch (const std::exception& e) { return std::string("unsupported layout: ") + e.what(); }
    return {};
}
}  // namespace

std::optional<std::string> loose_dlc_pack_name(std::string_view outer) {
    auto slash = outer.rfind('/');
    if (slash == std::string_view::npos || !outer.ends_with(".rpf")) return std::nullopt;
    auto folder = outer.substr(0, slash);
    auto pack_slash = folder.rfind('/');
    if (pack_slash == std::string_view::npos || pack_slash + 1 == folder.size()) return std::nullopt;
    auto parent = folder.substr(0, pack_slash);
    if (parent != "dlcpacks" && !parent.ends_with("/dlcpacks")) return std::nullopt;
    return std::string(folder.substr(pack_slash + 1));
}
std::optional<std::string> loose_dlc_target(const Discovery& d, const Override& record) {
    if (d.game_root.empty() || record.archive_path.empty()) return std::nullopt;
    auto outer = archive_segments(record.archive_path).front();
    if (outer == record.archive_path && record.inner_path.empty()) return std::nullopt;
    auto pack = loose_dlc_pack_name(outer);
    if (!pack) return std::nullopt;
    if (std::any_of(d.loose_dlc.begin(), d.loose_dlc.end(), [&](const auto& p) { return p.archive_path == outer; }))
        return pack;
    std::error_code ec;
    if (fs::exists(d.game_root / fs::path(outer), ec) || ec) return std::nullopt;
    return pack;
}
void collect_loose_dlc(Discovery& d) {
    if (d.game_root.empty()) return;
    std::set<std::string> whole;
    for (const auto& record : d.overrides)
        if (!record.archive_path.empty() && record.inner_path.empty()) whole.insert(record.archive_path);
    std::map<std::string, bool> stock;
    // Outer archive of each loose-pack member, empty for every other record.
    std::vector<std::string> owner(d.overrides.size());
    bool any = false;
    for (std::size_t i = 0; i < d.overrides.size(); ++i) {
        const auto& record = d.overrides[i];
        if (record.archive_path.empty()) continue;
        auto outer = archive_segments(record.archive_path).front();
        // The archive itself, or one a mod supplies whole, keeps the ordinary whole-redirect/edit rules.
        if ((outer == record.archive_path && record.inner_path.empty()) || whole.contains(outer) ||
            !loose_dlc_pack_name(outer))
            continue;
        auto [present, inserted] = stock.try_emplace(outer, false);
        // An unreadable game path is treated as present: stock archives are never shadowed by guesswork.
        if (inserted) {
            std::error_code ec;
            present->second = fs::exists(d.game_root / fs::path(outer), ec) || ec;
        }
        if (present->second) continue;
        owner[i] = std::move(outer);
        any = true;
    }
    if (!any) return;
    std::map<std::string, LooseDlcPack> found;
    std::vector<Override> kept;
    for (std::size_t i = 0; i < d.overrides.size(); ++i) {
        if (owner[i].empty()) {
            kept.push_back(std::move(d.overrides[i]));
            continue;
        }
        auto& entry = found[owner[i]];
        entry.archive_path = owner[i];
        entry.pack = *loose_dlc_pack_name(owner[i]);
        entry.files.push_back(std::move(d.overrides[i]));
    }
    d.overrides = std::move(kept);
    // Whole records still decide registration; buildable loose packs join them below.
    d.dlc_packs.clear();
    for (const auto& record : d.overrides)
        if (!record.archive_path.empty() && record.inner_path.empty())
            if (auto pack = dlc_pack_candidate(record.archive_path)) d.dlc_packs.push_back(std::move(*pack));
    bool registered = false;
    for (auto& [outer, pack] : found) {
        std::stable_sort(pack.files.begin(), pack.files.end(),
                         [](const auto& a, const auto& b) { return a.relative_path < b.relative_path; });
        std::erase(d.watched, outer);
        for (const auto& file : pack.files)
            if (file.inner_path.empty()) d.redirects.erase(file.archive_path);
        // A pack that is exactly one live-interior package: served with script-managed maps, mounted while disabled.
        if (auto interior =
                std::find_if(d.packages.begin(), d.packages.end(),
                             [&](const ModPackage& p) { return p.live_interior && p.id == pack.files.front().mod_id; });
            interior != d.packages.end() && std::all_of(pack.files.begin(), pack.files.end(),
                                                        [&](const Override& f) { return f.mod_id == interior->id; })) {
            pack.live_interior = interior->id;
            pack.inactive = !interior->enabled;
        }
        // A pack that is exactly one live change-set package: served unchanged, mounted while disabled.
        if (auto maps = std::find_if(
                d.packages.begin(), d.packages.end(),
                [&](const ModPackage& p) { return p.live_change_set && p.id == pack.files.front().mod_id; });
            maps != d.packages.end() && std::all_of(pack.files.begin(), pack.files.end(),
                                                    [&](const Override& f) { return f.mod_id == maps->id; })) {
            pack.live_change_set = maps->id;
            pack.inactive = !maps->enabled;
        }
        pack.skipped = layout_problem(pack);
        if (pack.skipped.empty()) pack.warnings = sanity(pack, tree(pack));
        if (pack.skipped.empty() && !d.loose_dlc_enabled) pack.skipped = "disabled by [Loader] LooseDlc=0";
        if (pack.skipped.empty()) {
            d.dlc_packs.push_back(pack.pack);
            registered = true;
        }
        d.loose_dlc.push_back(std::move(pack));
    }
    if (registered && (!d.suppress_dlclist || !d.suppress_gameconfig) &&
        std::find(d.watched.begin(), d.watched.end(), "update/update.rpf") == d.watched.end())
        d.watched.push_back("update/update.rpf");
}

LooseDlcBuild build_loose_dlc(const LooseDlcPack& pack, const fs::path& directory, const Crypto& crypto, bool enhanced,
                              BuildCache& cache, const Trace& trace, Converter* converter, bool script_maps) {
    if (!pack.skipped.empty()) throw std::runtime_error(pack.skipped);
    if (pack.files.empty()) throw std::runtime_error("pack has no files");
    auto root = tree(pack);
    // Without the persistent identity store the digests are computed for this build only.
    DigestCache local;
    Inputs inputs;
    Sha256 key_hash;
    add_text(key_hash, "SandLoader loose DLC archive");
    add_u64(key_hash, loose_dlc_format);
    add_text(key_hash, pack.archive_path);
    add_u64(key_hash, enhanced ? 1 : 0);
    add_text(key_hash, cache.crypto_identity(crypto));
    if (script_maps) add_text(key_hash, "script-managed maps (live interior)");
    // Legacy members to convert for Enhanced. Their conversion keys (bridge identity, setting, content) join the pack key,
    // so a reused pack never needs the bridge and a new bridge or setting rebuilds it.
    std::vector<const Override*> candidates;
    for (const auto& file : pack.files) {
        auto verified = cache.content(file.disk_path);
        if (!verified) verified = local.verify(file.disk_path);
        add_text(key_hash, inner_of(pack, file));
        add_u64(key_hash, verified->identity.size);
        add_text(key_hash, verified->digest);
        auto extension = normalize(fs::path(file.relative_path).extension().string());
        if (converter && enhanced && convert_kind(extension) && verified->identity.size >= 16 &&
            conversion_candidate(extension, prefix(file.disk_path), enhanced)) {
            add_text(key_hash, "convert:" + converter->key(*verified, extension, enhanced));
            candidates.push_back(&file);
        }
        inputs[&file] = std::move(*verified);
    }
    LooseDlcBuild result;
    result.key = key_hash.finish();
    auto leaf = fs::path(pack.archive_path).filename();
    auto folder = directory / result.key.substr(0, 32);
    result.path = folder / leaf;
    if (cache.usable()) {
        if (auto meta = read_meta(folder / meta_name);
            meta && meta->key == result.key && meta->archive == pack.archive_path) {
            std::error_code ec;
            auto size = fs::file_size(result.path, ec);
            if (!ec && size == meta->bytes)
                if (auto output = cache.content(result.path); output && output->digest == meta->sha256) {
                    result.bytes = size;
                    result.reused = true;
                    trace.debug("LOOSE DLC reuse pack={} key={} path={}", pack.pack, result.key,
                                trace_path(result.path));
                    return result;
                }
        }
    }
    // Converted members are held in memory while the pack is written. A Legacy member that is not converted keeps the
    // previous handling: its version check skips the pack. A YCD the bridge cannot handle is stored as it is; so is a
    // usable_unconverted member (collision, map, navmesh, path) when conversion is unavailable, but not when it failed,
    // unless it is a kept_on_failure YMAP/YTYP.
    Converted converted;
    for (const auto* file : candidates) {
        auto extension = normalize(fs::path(file->relative_path).extension().string());
        auto outcome = converter->convert(file->disk_path, file->relative_path, extension, enhanced);
        if (outcome.status == Converter::Status::converted)
            converted[file] = std::move(outcome.bytes);
        else if (outcome.status == Converter::Status::unchanged || extension == ".ycd" ||
                 (outcome.status == Converter::Status::unavailable && usable_unconverted(extension)) ||
                 (outcome.status == Converter::Status::failed && kept_on_failure(extension)))
            continue;
        else
            throw std::runtime_error(
                std::format("{}: Legacy resource was not converted: {}", file->relative_path, outcome.message));
    }
    // Live interiors: the maps start hidden in both Enabled states; SandLoader requests the enabled ones at level init.
    if (script_maps)
        for (const auto& file : pack.files) {
            if (normalize(fs::path(file.relative_path).extension().string()) != ".ymap") continue;
            auto found = converted.find(&file);
            auto bytes = found != converted.end() ? found->second : read_loose(file.disk_path);
            converted[&file] = map_data::script_managed(bytes);
            trace.debug("SL411 LIVE INTERIOR pack={} map={} served script-managed", pack.pack, file.relative_path);
        }
    auto layout = plan(root, leaf.string(), inputs, converted, crypto, enhanced, result.archives);
    fs::create_directories(folder);
    std::error_code ignored;
    // A missing record means "not built"; a crash between the two renames below therefore only costs a rebuild.
    fs::remove(folder / meta_name, ignored);
    auto temp = temporary(result.path);
    Meta meta{result.key, pack.archive_path, {}, layout.length};
    try {
        Output output(temp);
        emit(layout, output, 0);
        if (output.position() != layout.length)
            throw std::runtime_error("generated archive length differs from its layout");
        meta.sha256 = output.finish();
        if (fs::file_size(temp) != layout.length)
            throw std::runtime_error("generated archive size verification failed");
    } catch (...) {
        fs::remove(temp, ignored);
        throw;
    }
    publish(temp, result.path);
    record(folder, meta_text(meta), "loose DLC");
    result.bytes = layout.length;
    trace.debug("LOOSE DLC built pack={} key={} bytes={} nested_archives={} sha256={}", pack.pack, result.key,
                result.bytes, result.archives, meta.sha256);
    return result;
}
void prune_loose_dlc(const fs::path& directory, const std::set<std::string>& keep, const Trace& trace,
                     std::string_view label) {
    std::error_code ec;
    for (fs::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        auto name = trace_path(it->path().filename());
        if (keep.contains(name) || name.size() != 32 || name.find_first_not_of("0123456789abcdef") != std::string::npos)
            continue;
        std::error_code removed;
        if (!it->is_directory(removed)) continue;
        fs::remove_all(it->path(), removed);
        trace.debug("{} prune folder={} removed={}{}", label, trace_path(it->path()), !removed,
                    removed ? " error=" + removed.message() : std::string{});
    }
}
}  // namespace sandloader
