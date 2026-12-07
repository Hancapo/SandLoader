#pragma once
#include "build_cache.hpp"
#include <set>

// Unpacked ("loose") new DLC packs: mods/<mod>/update/x64/dlcpacks/<pack>/dlc.rpf/ as a folder, for a pack the game
// does not ship. Discovery moves those files out of the ordinary overrides into Discovery::loose_dlc; the builder packs
// each pack into a fresh RPF7 archive in the patch directory, which the hooks then serve like a packed dlc.rpf.
namespace sandloader {
class Converter;
// Bump whenever generated archive bytes, their cache key or the output layout change for identical inputs.
inline constexpr std::uint32_t loose_dlc_format = 1;
// "<pack>" when outer is an archive directly inside a dlcpacks/<pack>/ folder (component-bounded); else nullopt.
std::optional<std::string> loose_dlc_pack_name(std::string_view outer_archive);
// Pack name when this record targets the inside of a loose DLC pack's archive: a pack already collected in d, or a
// dlcpacks archive missing from d.game_root. nullopt without d.game_root.
std::optional<std::string> loose_dlc_target(const Discovery& d, const Override& record);
// Moves the files of unpacked new DLC packs from d.overrides into d.loose_dlc, checks their layout and sanity, and
// registers buildable packs (dlc_packs, update.rpf watch). Leaves d unchanged when there is none or no d.game_root.
void collect_loose_dlc(Discovery& d);
struct LooseDlcBuild {
    fs::path path;
    std::string key;
    std::uint64_t bytes = 0;
    std::size_t archives = 0;  // nested archives built from <name>.rpf folders
    bool reused = false;
};
// Packs one pack into directory/<key prefix>/<archive leaf> (temporary file + rename), or reuses that file when its
// recorded key and digest still match and the persistent cache is usable. Throws when the pack cannot be built.
// With a converter, Legacy members are converted for Enhanced first (convert.hpp); the key covers each conversion key.
// script_maps: every YMAP is stored with CMapData.flags bit 0 set (map_data::script_managed), whatever its package's
// Enabled state, so the bytes (and the archive the game's map cache keys by file time) never depend on it.
LooseDlcBuild build_loose_dlc(const LooseDlcPack& pack, const fs::path& directory, const Crypto& crypto, bool enhanced,
                              BuildCache& cache, const Trace& trace = {}, Converter* converter = nullptr,
                              bool script_maps = false);
// Best-effort removal of generated pack folders in directory whose name is not in keep. label names them in the log.
void prune_loose_dlc(const fs::path& directory, const std::set<std::string>& keep, const Trace& trace = {},
                     std::string_view label = "LOOSE DLC");

// ---- packed archives rebuilt for Enhanced ----------------------------------------------------------------------
// A whole archive a mod supplies (any <name>.rpf file) is read by Enhanced with NG tables keyed by its served name and
// size; OPEN or plain tables make it debug-break (docs/enhanced-rebuild.md). Such an archive is
// rebuilt with the loose-DLC writer: every entry kept (names, directory structure and order, binary bytes and sizes,
// resource data and flags), nested archives rebuilt the same way, tables NG for the name/size the game uses.
// Bump whenever rebuilt archive bytes, their cache key or the output layout change for identical inputs.
inline constexpr std::uint32_t rebuilt_archive_format = 1;
// Why the archive at path, served as leaf with its own size, needs rebuilding for Enhanced ("OPEN tables", "AES tables",
// "x64/a.rpf: NG tables keyed for another name or size", ...), or empty when it is readable as it is (correctly keyed NG
// at every level, a file that is not RPF7, or tables this material cannot read). Throws when the archive (or a nested
// one) is damaged. archives receives the number of nested archives read.
std::string rebuild_reason(const fs::path& path, std::string_view leaf, const Crypto& crypto,
                           std::size_t* archives = nullptr);
struct RebuiltArchive {
    fs::path path;
    std::string key, reason;
    std::uint64_t bytes = 0;
    std::size_t archives = 0,
                entries = 0;      // nested archives rebuilt; entries written (all levels, directories included)
    std::size_t converted = 0;    // Legacy members converted for Enhanced
    std::size_t unconverted = 0;  // Legacy members kept as they are (keep_unconverted only)
    bool reused = false;
};
// Rebuilds the whole-archive record (archive_path, disk_path) into directory/<key prefix>/<archive leaf> (temporary file
// + rename), or reuses that file when its recorded key and digest still match. nullopt: the archive needs no rebuild.
// The key covers the input's digest and size, the format, Crypto::material_digest() and Converter::identity_key().
// Legacy members are converted exactly like unpacked packs' (convert.hpp); one that must be but cannot be converted, or
// any read/write problem, throws. reuse_existing: reuse a matching file even without a usable persistent cache (live
// package generations: the game may have the startup's file open). wanted (optional) gets the reason; false: nullopt,
// the archive is not rebuilt (served as it is by the caller's choice). keep_unconverted: a member that must but cannot be
// converted (or a large Legacy resource) is kept as it is instead of failing the rebuild (part of the key).
std::optional<RebuiltArchive> rebuild_archive(const Override& whole, const fs::path& directory, const Crypto& crypto,
                                              BuildCache& cache, const Trace& trace = {},
                                              Converter* converter = nullptr, bool reuse_existing = false,
                                              const std::function<bool(std::string_view)>& wanted = {},
                                              bool keep_unconverted = false);
}  // namespace sandloader
