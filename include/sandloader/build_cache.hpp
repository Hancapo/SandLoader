#pragma once
#include "file_identity.hpp"
#include "layout.hpp"
#include "crypto.hpp"
#include "rpf.hpp"
#include <chrono>
#include <functional>
#include <memory>

namespace sandloader {
// Bump whenever prepared-entry bytes or the entry file layout change for identical inputs.
inline constexpr std::uint32_t build_cache_format = 1;
struct ConvertOptions {
    bool enabled = true;  // [Loader] ConvertLegacyAssets
    fs::path library;     // the bridge DLL; empty: no bridge (Legacy resources are rejected as before)
};
struct BuildCacheOptions {
    bool enabled = true;
    // Look up entries and digests without creating directories or writing anything (SandLoaderCheck --deep).
    bool read_only = false;
    // Empty: <patch directory>/buildcache, i.e. beside SandLoader/cache/rpf.cache (select_patch_directory).
    fs::path directory;
    // Generated loose DLC archives. Empty: <patch directory>/loosedlc. Written even when read_only is set.
    fs::path loose_dlc_directory;
    // Packed archives rebuilt with NG tables for Enhanced (loose_dlc.hpp rebuild_archive). Empty: <patch directory>/rebuilt,
    // whose stale folders are pruned. Set (live package generations): the startup's folder, reused, never pruned.
    fs::path rebuilt_directory;
    // Which archives that need it are rebuilt (whole-archive record, rebuild_reason text); empty: every one. A declined
    // archive is served as it is, for a reader that handles it in the game instead (the rebuild is then the fallback).
    std::function<bool(const Override&, std::string_view)> rebuild_wanted;
    // Rebuilt archives keep members that stay at a Legacy version (the bridge fails on them, or they exceed its limits)
    // instead of being withheld. Off: exactly the unpacked-pack rule (docs/enhanced-rebuild.md).
    bool rebuild_keep_unconverted = false;
    ConvertOptions convert;
    // The live interior hook is armed (native_interiors.hpp): live-interior packs are served with script-managed
    // YMAPs, disabled ones are mounted too, and gameconfig.xml reserves their interior proxies. Off: today's packs.
    bool live_interiors = false;
    // The live change-set hooks are armed (native_change_sets.hpp): disabled live change-set packs are mounted (their
    // GROUP_MAP_SP change sets are skipped by the hook) and gameconfig.xml reserves their interior proxies.
    bool live_change_sets = false;
};
// [Cache] Persistent=0|1 (default 1) and [Loader] ConvertLegacyAssets=0|1 (default 1) from SandLoader.ini; the bridge is
// SandLoader/SandLoaderConvert.dll beside the INI (which the loader keeps beside SandLoader.asi; layout.hpp).
BuildCacheOptions build_cache_options(const fs::path& ini);

// Everything that affects the bytes prepare() produces for one replaced binary entry.
struct EntryKeyInputs {
    std::string content_digest;  // SHA-256 of the replacement file
    std::uint64_t content_size = 0;
    Entry original;               // stock entry: padding target, kind and NG flag
    std::string ng_name;          // NG key-derivation name; only when original.encrypted==1
    std::string crypto_identity;  // Crypto::material_digest(); only when original.encrypted==1
    bool enhanced = false;
};
// Hex SHA-256 over the format version, deflate_identity() and every EntryKeyInputs field.
std::string entry_cache_key(const EntryKeyInputs&);

// Persistent store for one build: a DigestCache (digests.v1) plus content-addressed prepared entries
// (entries/<2 hex>/<key>.bin, each with header, payload SHA-256 and the time it took to build). Every failure is
// non-fatal: the caller recomputes and the output bytes are the same with the cache on or off.
class BuildCache {
public:
    BuildCache(BuildCacheOptions options, fs::path output_root, const Trace& trace);
    ~BuildCache();
    bool usable();
    // Content digest via the identity store (rehashes only when path/size/time/file ID changed).
    std::optional<VerifiedFile> content(const fs::path& path);
    void forget(const fs::path& path);
    // Crypto::material_digest(), computed at most once per build.
    const std::string& crypto_identity(const Crypto& crypto);
    std::optional<Bytes> lookup(const std::string& key);
    void store(const std::string& key, const Bytes& payload, std::chrono::microseconds cost);
    // Saves the identity store and emits the single SL200 summary line.
    void finish(BuildCacheStats& stats);

private:
    fs::path entry_path(const std::string& key) const;
    void problem(std::string_view code, const std::string& text);
    BuildCacheOptions options_;
    fs::path output_root_;
    const Trace& trace_;
    std::optional<bool> ready_;
    std::optional<std::string> crypto_identity_;
    std::unique_ptr<DigestCache> digests_;
    BuildCacheStats stats_;
    std::chrono::steady_clock::time_point started_ = std::chrono::steady_clock::now();
    unsigned write_failures_ = 0;
};
}  // namespace sandloader
