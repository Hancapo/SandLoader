#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include "trace.hpp"

namespace sandloader {
using Bytes = std::vector<std::uint8_t>;
namespace fs = std::filesystem;
struct Override {
    fs::path disk_path;
    std::string relative_path, archive_path, inner_path;
    std::optional<Bytes> generated;
    std::string mod_id;
    int priority = 0;
};
struct ModPackage {
    std::string id, name, version, author, description;
    fs::path root, image;
    std::vector<std::string> types;
    int priority = 100;
    bool enabled = true, valid = true, scan_complete = false;
    // A new-interior package that switches live (Discovery::live_interiors): mounted whatever Enabled says.
    bool live_interior = false;
    // A DLC map pack switched with the game's own map change sets (Discovery::live_change_sets): mounted whatever
    // Enabled says; disabled means its GROUP_MAP_SP change sets are not applied.
    bool live_change_set = false;
};
// An unpacked new DLC pack: files under SandLoader/mods/.../dlcpacks/<pack>/dlc.rpf/ whose archive is neither in the game nor
// supplied whole by a mod. The builder packs them into a fresh RPF7 archive served like a packed dlc.rpf.
struct LooseDlcPack {
    std::string archive_path, pack;     // update/x64/dlcpacks/<pack>/dlc.rpf and <pack>
    std::vector<Override> files;        // resolved winners inside archive_path, sorted by relative path
    std::vector<std::string> warnings;  // sanity findings; the pack is still built
    std::string skipped;                // nonempty: not built (reason); its files are dropped
    std::string live_interior;          // owning live-interior package: its YMAPs are served script-managed
    std::string live_change_set;        // owning live change-set package (served unchanged, mounted while disabled)
    bool inactive = false;              // that package is disabled: mounted, but its interior/change sets stay off
};
// A new MLO interior shipped as one unpacked DLC pack whose maps SandLoader serves "off by default"
// (CMapData.flags bit 0) and switches with the game's IPL functions (docs/live-interiors.md).
struct LiveInteriorMap {
    std::string name;                    // map data slot: YMAP stem, lowercase
    std::uint32_t hash = 0, parent = 0;  // lowercase name hashes; parent is 0 or another map of the package
    std::array<float, 6> entities{};     // CMapData entity extents (min xyz, max xyz)
    bool interior = false;               // places the package's MLO instance (at most one per map)
    std::uint32_t archetype = 0;         // its MLO archetype name hash
    unsigned depth = 0;                  // parent chain length inside the package
};
struct LiveInteriorPackage {
    std::string mod_id, pack, archive;       // package folder, DLC pack name, update/x64/dlcpacks/<pack>/dlc.rpf
    std::vector<LiveInteriorMap> maps;       // parents first
    std::vector<std::string> files;          // streamable members (lowercase leaf names)
    std::vector<std::string> file_archives;  // the pack's map archive holding each of files (same order)
    std::vector<std::uint32_t> archetypes;   // archetype names defined by the package's YTYPs
    std::string refusal;                     // empty: switches live; otherwise why it stays restart-only
    std::size_t proxies() const;             // interior proxies the package adds (one per MLO map)
};
// A DLC map pack made only of story-mode map change sets (docs/live-dlc-maps.md): one unpacked new DLC
// pack whose content.xml registers disabled RPF_FILE map archives that only its GROUP_MAP_SP change sets enable. The
// game's per-pack change-set functions apply (Enabled) or revert it while the game runs.
struct LiveChangeSet {
    std::string name;                   // changeSetName as setup2.xml lists it
    std::uint32_t hash = 0;             // lowercase name hash (what the pack's group list stores)
    std::vector<std::string> archives;  // map archives it enables (pack-relative, x64/...)
    bool loading_screen = false;        // requiresLoadingScreen (SandLoader suppresses it for its own calls)
};
struct LiveChangeSetMap {
    std::string name;  // YMAP stem, lowercase
    std::uint32_t hash = 0;
    std::array<float, 6> area{};  // union of streaming and entity extents (min xyz, max xyz)
    bool overlay = false;         // in an overlay archive: a stock map of the same name is replaced
    bool interior = false;        // places an MLO instance
    std::uint32_t archetype = 0;  // its MLO archetype
};
struct LiveChangeSetPackage {
    std::string mod_id, pack, archive;          // package folder, DLC pack name, update/x64/dlcpacks/<pack>/dlc.rpf
    std::uint32_t name_hash = 0;                // setup2.xml <nameHash>, lowercase (the pack record's +128)
    std::vector<LiveChangeSet> sets;            // GROUP_MAP_SP, setup2.xml order
    std::vector<LiveChangeSetMap> maps;         // every YMAP of the pack
    std::vector<std::string> files;             // streamable members (lowercase leaf names)
    std::vector<std::string> file_archives;     // the map archive holding each of files (same order)
    std::vector<std::string> overlay_archives;  // map archives registered with overlay=true
    std::string refusal;                        // empty: switches live; otherwise why it stays restart-only
    std::size_t proxies() const;                // interior proxies its MLO maps need
};
struct Discovery {
    std::vector<Override> overrides;
    // MSVC bucket/list order determines the first matching suffix; do not reserve or sort.
    std::unordered_map<std::string, fs::path> redirects;
    std::vector<std::string> watched, dlc_packs, diagnostics;
    bool suppress_dlclist = false, suppress_gameconfig = false;
    std::vector<ModPackage> packages;
    std::vector<std::string> conflicts;
    std::vector<Override> candidates;
    std::vector<LooseDlcPack> loose_dlc;
    // Set by discover(): the game folder (layout::game_of_mods) and [Loader] LooseDlc; loose packs need both.
    fs::path game_root;
    bool loose_dlc_enabled = true;
    // Every package that places an MLO interior from an unpacked DLC pack (live_interiors.hpp).
    std::vector<LiveInteriorPackage> live_interiors;
    // Every package whose unpacked DLC pack carries map change sets (live_change_sets.hpp).
    std::vector<LiveChangeSetPackage> live_change_sets;
};
struct PatchSource {
    std::uint64_t offset = 0, length = 0;
    std::string path;
};
struct PatchSpan {
    std::uint64_t offset = 0;
    Bytes bytes;
    bool require_full_read = false;
    std::string source_path;
    std::vector<PatchSource> sources;
};
struct ArchivePatch {
    std::string path;
    std::vector<PatchSpan> spans;
    std::uint64_t original_size = 0, virtual_size = 0;
};
// Persistent build cache counters (see build_cache.hpp); all zero when the cache is off.
struct BuildCacheStats {
    bool enabled = false;
    std::size_t hits = 0, misses = 0, stored = 0, rejected = 0, digests_reused = 0, digests_hashed = 0;
    std::uint64_t saved_us = 0;
    fs::path directory;
};
// Legacy -> Enhanced conversion counters (convert.hpp); all zero when no mod file needed conversion.
struct ConvertStats {
    std::size_t candidates = 0, converted = 0, cached = 0, unchanged = 0, failed = 0, unavailable = 0;
    std::uint64_t bridge_us = 0;        // time spent inside the bridge
    std::string bridge;                 // SL107 bridge state: loaded, unused, disabled, missing, or why it is unusable
    std::vector<std::string> failures;  // "<path>: reason" for each file the bridge could not convert (SL196)
};
struct BuildResult {
    std::vector<ArchivePatch> patches;
    std::vector<std::string> diagnostics;
    fs::path patched_cache;
    std::vector<std::string> failed_archives;
    BuildCacheStats cache;
    ConvertStats convert;
    // Built loose DLC packs: archive path -> generated archive, redirected like a packed dlc.rpf.
    std::unordered_map<std::string, fs::path> loose_dlc;
    // Loose packs that could not be built ("<archive>: reason"); never package-composition failures.
    std::vector<std::string> loose_dlc_failures;
    // Enhanced only: whole archives a mod supplies whose tables the game cannot read (OPEN, or NG keyed for another
    // name/size, at any nesting depth), rebuilt with NG tables. Archive path -> rebuilt file, served instead of the mod's.
    std::unordered_map<std::string, fs::path> rebuilt;
    // Whole archives that needed rebuilding but could not be rebuilt ("<archive>: reason"); never package failures.
    std::vector<std::string> rebuild_failures;
    // Their archive paths: never served (the game would crash reading them); the stock file, if any, is used instead.
    std::vector<std::string> withheld;
};
struct BuildCacheOptions;
std::string normalize(std::string_view path);
std::string normalize_hook_path(std::string_view path);
std::string lower_ascii(std::string_view text);
bool detect_enhanced(const fs::path& game_root, std::string_view executable_name = {});
Override classify(fs::path disk_path, std::string relative_path);
std::vector<std::string> archive_segments(std::string_view archive);
void add_override(Discovery& discovery, Override value);
Discovery discover(const fs::path& mods, const fs::path& config = {});
std::vector<Override> resolve_overrides(std::vector<Override> records, std::vector<std::string>* conflicts = nullptr);
// matched (optional): receives the redirect's archive path (the d.redirects key).
const fs::path* redirect_for(const Discovery&, std::string_view path, bool worker = false,
                             const std::string** matched = nullptr);
// "<pack>" for a whole-archive record under dlcpacks/ (first 'dlcpacks/' substring, as the recovered builder does).
std::optional<std::string> dlc_pack_candidate(std::string_view archive_path);
// The buildable loose DLC pack whose archive the hooked path names (same suffix rules as whole redirects).
const LooseDlcPack* loose_dlc_for(const Discovery&, std::string_view path, bool worker = false);
std::optional<std::string> watched_for(const Discovery&, std::string_view path);
std::size_t overlay_read(const ArchivePatch&, std::uint64_t offset, std::span<std::uint8_t> buffer,
                         std::size_t physical_count, const Trace& applied_source = {}, bool respect_full_read = true);
std::string merge_dlc(std::string stock, const std::vector<std::string>& packs, const Trace& trace = {});
bool raise_minimum(std::string& xml, std::string_view anchor, std::string_view prefix, int minimum);
// Adds extra to the first decimal value after prefix following anchor; false when absent or out of range.
bool raise_by(std::string& xml, std::string_view anchor, std::string_view prefix, int extra);
// interior_proxies: InteriorProxy pool slots reserved for mounted live-interior packs (live_interiors.hpp).
std::string patch_gameconfig(std::string xml, int interior_proxies = 0);
BuildResult build_patches(const fs::path& game_root, const Discovery& discovery, const fs::path& module_root = {},
                          std::optional<bool> enhanced = std::nullopt, const Trace& trace = {},
                          const Trace& progress = {}, const BuildCacheOptions* cache = nullptr);
}  // namespace sandloader
