#pragma once
#include "build_cache.hpp"
#include "sl_convert.h"

// Legacy -> Enhanced resource conversion (docs/conversion.md). On Enhanced, a mod resource whose RSC7
// version is the Legacy one for its extension is converted by the optional NativeAOT bridge SandLoaderConvert.dll
// (converter/, ABI in sl_convert.h) before the builder uses it. Every outcome, failures included, is kept in the
// persistent build cache, so a warm launch never loads the bridge. Without the bridge, or with [Loader]
// ConvertLegacyAssets=0, Legacy YTD/YDR/YDD/YFT/YPT/YCD are rejected exactly as before, while YBN/YNV/YND/YMAP/YTYP
// (whose version is the same in both editions) are used as they are.
namespace sandloader {
// Bump whenever a conversion cache entry's payload layout or key changes.
inline constexpr std::uint32_t convert_format = 1;
// Larger inputs are not converted. Output must stay below the RPF7 24-bit stored-size sentinel (it also fits a cache entry).
inline constexpr std::uint64_t convert_input_limit = 128ull << 20, convert_output_limit = 0xfffffe;
// SL_CONVERT_* kind for a resource extension (".ytd", ...); 0 when the extension is never converted.
std::uint32_t convert_kind(std::string_view extension);
// RSC7 version a converted file must have for this extension and edition (YCD: 46 in both); 0 when none.
unsigned converted_version(std::string_view extension, bool enhanced);
// Extensions whose RSC7 version is the same in both editions (YCD 46, YBN 43, YMAP/YTYP/YNV 2, YND 1): every Enhanced file
// goes to the bridge, which tells the editions apart by the content; "unchanged" (already Enhanced) is then accepted.
bool shared_version(std::string_view extension);
// The shared-version extensions other than YCD: used as they are when conversion is unavailable (no bridge, an unusable
// one, ConvertLegacyAssets=0), as before conversion covered them. A failed conversion still rejects them, except for
// kept_on_failure ones.
bool usable_unconverted(std::string_view extension);
// YMAP/YTYP loaded unconverted before conversion covered them; a conversion the bridge fails keeps the original file
// (SL196 says so) instead of rejecting it, which in package mode would drop the whole package composition.
bool kept_on_failure(std::string_view extension);
// Whether a file starting with header (its first 16 bytes) is a resource this build hands to the bridge: Enhanced target,
// RSC7, and a Legacy version for its extension (YTD 13, YDR/YDD 165, YFT 162 or 160, YPT 68) or a shared_version one.
bool conversion_candidate(std::string_view extension, std::span<const std::uint8_t> header, bool enhanced);

// One build's conversions. Not thread-safe; calls into the process-wide bridge are serialized.
class Converter {
public:
    enum class Status {
        converted,    // bytes: validated RSC7 output for the target edition
        unchanged,    // shared_version file the bridge read as the target edition already: use the file as it is
        failed,       // the bridge could not convert it (SL196); the file is rejected
        unavailable,  // conversion is off or the bridge is missing/unusable (SL197 once per build); usable_unconverted
                      // files are then used as they are, the others rejected as before
    };
    struct Result {
        Status status = Status::unavailable;
        Bytes bytes;
        std::string message;
    };
    Converter(ConvertOptions options, BuildCache& cache, const Trace& trace);
    // Converts one mod file (a conversion_candidate) to the edition; label names it in the log.
    Result convert(const fs::path& source, std::string_view label, std::string_view extension, bool enhanced);
    // The same for a member read out of a packed archive (its RSC7 payload); cached by its content like a file.
    Result convert(Bytes input, std::string_view label, std::string_view extension, bool enhanced);
    // The cache key convert() uses for this content, without reading the file or loading the bridge. Generated loose DLC
    // pack keys include it, so a new bridge or a changed setting rebuilds the pack.
    std::string key(const VerifiedFile& input, std::string_view extension, bool enhanced);
    // What every conversion of this build depends on besides the content: the setting, format, ABI and bridge identity.
    // Rebuilt packed archives (loose_dlc.hpp) key on it, as their members are only known by the archive's digest.
    std::string identity_key();
    // Emits the SL107 summary when any file needed conversion and copies the counters.
    void finish(ConvertStats& stats);

private:
    const std::string& identity();
    std::string entry_key(std::string_view digest, std::uint64_t size, std::uint32_t kind, bool enhanced);
    // Shared by both convert() forms: the setting/bridge checks (nullopt: go on) and the cached outcome for key.
    std::optional<Result> precheck(std::uint32_t kind);
    std::optional<Result> cached(const std::string& key, std::string_view label, std::string_view extension,
                                 bool enhanced);
    Result run(std::span<const std::uint8_t> input, const std::string& key,
               std::chrono::steady_clock::time_point started, std::string_view label, std::string_view extension,
               bool enhanced);
    void unavailable(const std::string& reason);
    Result remember(const std::string& key, Result result, std::chrono::microseconds cost, std::string_view label,
                    std::string_view extension, bool cached);
    ConvertOptions options_;
    BuildCache& cache_;
    const Trace& trace_;
    std::optional<std::string> identity_;  // SHA-256 of the bridge DLL; empty when it is missing
    std::string bridge_state_;             // SL107 bridge=...
    bool reported_ = false;                // SL197 already logged
    ConvertStats stats_;
};
}  // namespace sandloader
