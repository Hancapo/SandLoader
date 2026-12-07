#include "sandloader/convert.hpp"
#include <cstring>
#include <map>
#include <mutex>

namespace sandloader {
namespace {
constexpr std::uint32_t rsc7_magic = 0x37435352;
// Cache payload: one status byte, then the converted file (converted) or the bridge's UTF-8 message (unchanged/failed).
constexpr std::uint8_t entry_converted = 'C', entry_unchanged = 'U', entry_failed = 'F';
constexpr std::uint32_t error_capacity = 1024;
std::uint32_t u32(std::span<const std::uint8_t> bytes, std::size_t at) {
    std::uint32_t value;
    std::memcpy(&value, bytes.data() + at, 4);
    return value;
}
void add_u64(Sha256& hash, std::uint64_t value) {
    std::uint8_t bytes[8];
    for (unsigned i = 0; i < 8; ++i) bytes[i] = static_cast<std::uint8_t>(value >> (8 * i));
    hash.add(bytes);
}
void add_text(Sha256& hash, std::string_view text) {
    add_u64(hash, text.size());
    hash.add({reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
}
std::string_view kind_name(std::uint32_t kind) {
    switch (kind) {
    case SL_CONVERT_YTD: return "ytd";
    case SL_CONVERT_YDR: return "ydr";
    case SL_CONVERT_YDD: return "ydd";
    case SL_CONVERT_YFT: return "yft";
    case SL_CONVERT_YCD: return "ycd";
    case SL_CONVERT_YPT: return "ypt";
    case SL_CONVERT_YBN: return "ybn";
    case SL_CONVERT_YMAP: return "ymap";
    case SL_CONVERT_YTYP: return "ytyp";
    case SL_CONVERT_YNV: return "ynv";
    case SL_CONVERT_YND: return "ynd";
    default: return "?";
    }
}
// Problem with converted bytes, or empty when they are a usable RSC7 file of the expected version.
std::string output_problem(std::span<const std::uint8_t> bytes, std::string_view extension, bool enhanced) {
    if (bytes.size() < 16 || u32(bytes, 0) != rsc7_magic) return "bridge output is not an RSC7 resource";
    if (bytes.size() > convert_output_limit)
        return std::format("converted file is {} bytes, beyond the 16 MiB RPF7 resource limit", bytes.size());
    if (u32(bytes, 4) != converted_version(extension, enhanced))
        return std::format("bridge wrote version {} (expected {})", u32(bytes, 4),
                           converted_version(extension, enhanced));
    return {};
}

// One bridge per DLL path for the whole process. A NativeAOT runtime cannot be unloaded, so a loaded bridge (even one
// rejected for its ABI, whose runtime may already be up) stays loaded until exit.
struct Bridge {
    std::mutex call;  // one sl_convert at a time (the bridge serializes as well)
    sl_convert_fn convert = nullptr;
    sl_convert_free_fn release = nullptr;
    std::string problem;  // nonempty: unusable for the rest of the process (guarded by call)
};
std::mutex bridges_mutex;
std::map<std::wstring, std::unique_ptr<Bridge>> bridges;

// SEH guards: managed exceptions never leave the bridge, so a fault here is a native defect; it fails the call instead of
// the game. No C++ objects live in these frames.
DWORD guarded_abi(sl_convert_abi_fn function, std::uint32_t* abi) noexcept {
    __try {
        *abi = function();
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return GetExceptionCode(); }
}
DWORD guarded_convert(sl_convert_fn function, std::uint32_t kind, std::uint32_t target, const std::uint8_t* data,
                      std::uint64_t size, std::uint8_t** out, std::uint64_t* out_size, char* error,
                      std::int32_t* status) noexcept {
    __try {
        *status = function(kind, target, data, size, out, out_size, error, error_capacity);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return GetExceptionCode(); }
}
// Loads lazily on the first conversion that misses the cache: on the build worker, never under the loader lock.
Bridge& bridge(const fs::path& path) {
    std::lock_guard lock(bridges_mutex);
    auto& slot = bridges[path.wstring()];
    if (slot) return *slot;
    slot = std::make_unique<Bridge>();
    auto& loaded = *slot;
    // Full path only; the bridge's own imports resolve from its folder and System32, never the game's DLL search path.
    auto module =
        LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) {
        loaded.problem = std::format("cannot be loaded (win32 error {})", GetLastError());
        return loaded;
    }
    auto abi_function = reinterpret_cast<sl_convert_abi_fn>(GetProcAddress(module, "sl_convert_abi"));
    auto convert = reinterpret_cast<sl_convert_fn>(GetProcAddress(module, "sl_convert"));
    auto release = reinterpret_cast<sl_convert_free_fn>(GetProcAddress(module, "sl_convert_free"));
    if (!abi_function || !convert || !release) {
        loaded.problem = "does not export sl_convert_abi/sl_convert/sl_convert_free";
        return loaded;
    }
    std::uint32_t abi = 0;
    if (auto code = guarded_abi(abi_function, &abi)) {
        loaded.problem = std::format("faulted in sl_convert_abi (0x{:08x})", code);
        return loaded;
    }
    if (abi != SL_CONVERT_ABI) {
        loaded.problem = std::format("has ABI {} but this SandLoader needs ABI {}", abi, SL_CONVERT_ABI);
        return loaded;
    }
    loaded.convert = convert;
    loaded.release = release;
    return loaded;
}
}  // namespace

std::uint32_t convert_kind(std::string_view extension) {
    if (extension == ".ytd") return SL_CONVERT_YTD;
    if (extension == ".ydr") return SL_CONVERT_YDR;
    if (extension == ".ydd") return SL_CONVERT_YDD;
    if (extension == ".yft") return SL_CONVERT_YFT;
    if (extension == ".ycd") return SL_CONVERT_YCD;
    if (extension == ".ypt") return SL_CONVERT_YPT;
    if (extension == ".ybn") return SL_CONVERT_YBN;
    if (extension == ".ymap") return SL_CONVERT_YMAP;
    if (extension == ".ytyp") return SL_CONVERT_YTYP;
    if (extension == ".ynv") return SL_CONVERT_YNV;
    if (extension == ".ynd") return SL_CONVERT_YND;
    return 0;
}
bool usable_unconverted(std::string_view extension) {
    return extension == ".ybn" || extension == ".ymap" || extension == ".ytyp" || extension == ".ynv" ||
           extension == ".ynd";
}
bool kept_on_failure(std::string_view extension) { return extension == ".ymap" || extension == ".ytyp"; }
bool shared_version(std::string_view extension) { return extension == ".ycd" || usable_unconverted(extension); }
unsigned converted_version(std::string_view extension, bool enhanced) {
    return extension == ".ycd" ? 46 : resource_version(extension, enhanced);
}
bool conversion_candidate(std::string_view extension, std::span<const std::uint8_t> header, bool enhanced) {
    if (!enhanced || header.size() < 16 || u32(header, 0) != rsc7_magic) return false;
    auto version = u32(header, 4);
    if (extension == ".ytd") return version == 13;
    if (extension == ".ydr" || extension == ".ydd") return version == 165;
    // 160: an older Legacy tool build with the same layout (vanilla Legacy mod kits); FiveFury reads it as Legacy.
    if (extension == ".yft") return version == 162 || version == 160;
    if (extension == ".ypt") return version == 68;
    if (shared_version(extension)) return version == converted_version(extension, enhanced);
    return false;
}

Converter::Converter(ConvertOptions options, BuildCache& cache, const Trace& trace)
    : options_(std::move(options)), cache_(cache), trace_(trace) {
    stats_.bridge =
        !options_.enabled ? "disabled ([Loader] ConvertLegacyAssets=0)" : "unused (every result came from the cache)";
}
const std::string& Converter::identity() {
    if (identity_) return *identity_;
    identity_.emplace();
    std::error_code ec;
    if (options_.library.empty() || !fs::is_regular_file(options_.library, ec)) return *identity_;
    // The persistent identity store avoids rehashing an unchanged DLL on every launch.
    if (auto known = cache_.content(options_.library))
        *identity_ = known->digest;
    else
        try {
            *identity_ = file_sha256(options_.library);
        } catch (const std::exception&) { identity_->clear(); }
    return *identity_;
}
std::string Converter::entry_key(std::string_view digest, std::uint64_t size, std::uint32_t kind, bool enhanced) {
    Sha256 hash;
    add_text(hash, "SandLoader converted resource");
    add_u64(hash, convert_format);
    add_u64(hash, SL_CONVERT_ABI);
    add_text(hash, identity());
    add_u64(hash, kind);
    add_u64(hash, enhanced ? SL_CONVERT_ENHANCED : SL_CONVERT_LEGACY);
    add_text(hash, digest);
    add_u64(hash, size);
    return hash.finish();
}
std::string Converter::key(const VerifiedFile& input, std::string_view extension, bool enhanced) {
    if (!options_.enabled) return "disabled";
    return entry_key(input.digest, input.identity.size, convert_kind(extension), enhanced);
}
void Converter::unavailable(const std::string& reason) {
    stats_.bridge = reason;
    if (reported_) return;
    reported_ = true;
    trace_("WARN SL197 CONVERT bridge {}: Legacy resources stay unconverted; models, textures, animations and "
           "particles are "
           "rejected as before, collisions, maps, navmeshes and paths (YBN/YMAP/YTYP/YNV/YND) are used as they are",
           reason);
}
Converter::Result Converter::remember(const std::string& key, Result result, std::chrono::microseconds cost,
                                      std::string_view label, std::string_view extension, bool cached) {
    if (!cached && !key.empty()) {
        Bytes payload;
        if (result.status == Status::converted) {
            payload.reserve(result.bytes.size() + 1);
            payload.push_back(entry_converted);
            payload.insert(payload.end(), result.bytes.begin(), result.bytes.end());
        } else {
            payload.push_back(result.status == Status::unchanged ? entry_unchanged : entry_failed);
            payload.insert(payload.end(), result.message.begin(), result.message.end());
        }
        cache_.store(key, payload, cost);
    }
    const char* origin = cached ? " (cached)" : "";
    switch (result.status) {
    case Status::converted:
        if (cached) {
            ++stats_.cached;
            trace_.debug("CONVERT cached path={} kind={} bytes={}", label, kind_name(convert_kind(extension)),
                         result.bytes.size());
        } else {
            ++stats_.converted;
            trace_("SL106 CONVERT converted path={} kind={} to_version={} bytes={} ms={}", label,
                   kind_name(convert_kind(extension)), u32(result.bytes, 4), result.bytes.size(), cost.count() / 1000);
        }
        break;
    case Status::unchanged:
        ++stats_.unchanged;
        trace_.debug("CONVERT unchanged path={} kind={}{}: {}", label, kind_name(convert_kind(extension)), origin,
                     result.message);
        break;
    default:
        ++stats_.failed;
        stats_.failures.push_back(std::format("{}: {}", label, result.message));
        trace_("WARN SL196 CONVERT failed path={} kind={}{}: {}; {}", label, kind_name(convert_kind(extension)), origin,
               result.message,
               kept_on_failure(extension) ? "the original file is used unconverted" : "it is not converted");
        break;
    }
    return result;
}
std::string Converter::identity_key() {
    if (!options_.enabled) return "disabled";
    Sha256 hash;
    add_text(hash, "SandLoader conversion identity");
    add_u64(hash, convert_format);
    add_u64(hash, SL_CONVERT_ABI);
    add_text(hash, identity());
    return hash.finish();
}
std::optional<Converter::Result> Converter::precheck(std::uint32_t kind) {
    auto give_up = [&](std::string reason) {
        ++stats_.unavailable;
        Result result;
        result.status = Status::unavailable;
        result.message = std::move(reason);
        return std::optional<Result>(std::move(result));
    };
    if (!kind) return give_up("not a convertible resource type");
    if (!options_.enabled) return give_up("conversion is disabled by [Loader] ConvertLegacyAssets=0");
    if (identity().empty()) {
        unavailable("missing: " + (options_.library.empty() ? std::string("no SandLoaderConvert.dll configured")
                                                            : trace_path(options_.library) + " not found"));
        return give_up("SandLoaderConvert.dll is not installed");
    }
    return std::nullopt;
}
std::optional<Converter::Result> Converter::cached(const std::string& key, std::string_view label,
                                                   std::string_view extension, bool enhanced) {
    auto hit = cache_.lookup(key);
    if (!hit || hit->empty()) return std::nullopt;
    Result cached;
    std::span<const std::uint8_t> body(hit->data() + 1, hit->size() - 1);
    if ((*hit)[0] == entry_converted && output_problem(body, extension, enhanced).empty()) {
        cached.status = Status::converted;
        cached.bytes.assign(body.begin(), body.end());
        return remember(key, std::move(cached), {}, label, extension, true);
    }
    if ((*hit)[0] == entry_unchanged || (*hit)[0] == entry_failed) {
        cached.status = (*hit)[0] == entry_unchanged ? Status::unchanged : Status::failed;
        cached.message.assign(body.begin(), body.end());
        return remember(key, std::move(cached), {}, label, extension, true);
    }
    return std::nullopt;
}
Converter::Result Converter::convert(const fs::path& source, std::string_view label, std::string_view extension,
                                     bool enhanced) {
    ++stats_.candidates;
    const auto kind = convert_kind(extension);
    if (auto refused = precheck(kind)) return std::move(*refused);
    // Warm path: the identity store gives the content digest without reading the file, and the cache gives the result.
    std::string key;
    std::uint64_t known_size = 0;
    std::string known_digest;
    if (auto content = cache_.content(source)) {
        known_size = content->identity.size;
        known_digest = content->digest;
        key = entry_key(known_digest, known_size, kind, enhanced);
        if (auto hit = cached(key, label, extension, enhanced)) return std::move(*hit);
    }
    auto started = std::chrono::steady_clock::now();
    std::error_code ec;
    auto size = fs::file_size(source, ec);
    if (ec) throw std::runtime_error("cannot size " + trace_path(source) + ": " + ec.message());
    if (size > convert_input_limit) {
        Result result;
        result.status = Status::failed;
        result.message =
            std::format("file is {} bytes; files above {} MiB are not converted", size, convert_input_limit >> 20);
        return remember(
            size == known_size ? key : std::string{}, std::move(result),
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started), label,
            extension, false);
    }
    auto input = read_loose(source);
    // Key on what was actually read, so a file changed after its identity check never stores a stale result.
    auto digest = sha256(input);
    if (digest != known_digest || input.size() != known_size) {
        if (!key.empty()) cache_.forget(source);
        key = entry_key(digest, input.size(), kind, enhanced);
    }
    return run(input, key, started, label, extension, enhanced);
}
Converter::Result Converter::convert(Bytes input, std::string_view label, std::string_view extension, bool enhanced) {
    ++stats_.candidates;
    const auto kind = convert_kind(extension);
    if (auto refused = precheck(kind)) return std::move(*refused);
    auto started = std::chrono::steady_clock::now();
    auto key = entry_key(sha256(input), input.size(), kind, enhanced);
    if (auto hit = cached(key, label, extension, enhanced)) return std::move(*hit);
    if (input.size() > convert_input_limit) {
        Result result;
        result.status = Status::failed;
        result.message = std::format("file is {} bytes; files above {} MiB are not converted", input.size(),
                                     convert_input_limit >> 20);
        return remember(
            key, std::move(result),
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started), label,
            extension, false);
    }
    return run(input, key, started, label, extension, enhanced);
}
Converter::Result Converter::run(std::span<const std::uint8_t> input, const std::string& key,
                                 std::chrono::steady_clock::time_point started, std::string_view label,
                                 std::string_view extension, bool enhanced) {
    Result result;
    const auto kind = convert_kind(extension);
    auto elapsed = [&] {
        return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started);
    };
    auto give_up = [&](std::string reason) {
        ++stats_.unavailable;
        result.status = Status::unavailable;
        result.message = std::move(reason);
        return result;
    };
    auto& loaded = bridge(options_.library);
    std::uint8_t* out = nullptr;
    std::uint64_t out_size = 0;
    char error[error_capacity]{};
    std::int32_t status = SL_CONVERT_ERROR;
    {
        std::lock_guard lock(loaded.call);
        if (!loaded.problem.empty()) {
            unavailable(trace_path(options_.library.filename()) + " " + loaded.problem);
            return give_up("SandLoaderConvert.dll " + loaded.problem);
        }
        stats_.bridge = "loaded";
        auto bridge_started = std::chrono::steady_clock::now();
        auto fault = guarded_convert(loaded.convert, kind, enhanced ? SL_CONVERT_ENHANCED : SL_CONVERT_LEGACY,
                                     input.data(), input.size(), &out, &out_size, error, &status);
        stats_.bridge_us +=
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - bridge_started)
                .count();
        if (fault) {
            // The bridge's state is unknown after a fault: never call it again in this process. Not cached.
            loaded.problem = std::format("faulted (exception 0x{:08x}) while converting {}", fault, label);
            unavailable(trace_path(options_.library.filename()) + " " + loaded.problem);
            return give_up("SandLoaderConvert.dll " + loaded.problem);
        }
        if (status == SL_CONVERT_CONVERTED) {
            struct Release {
                sl_convert_free_fn release;
                std::uint8_t* p;
                ~Release() {
                    if (p) release(p);
                }
            } owned{loaded.release, out};
            if (!out && out_size) throw std::runtime_error("bridge returned no output buffer");
            if (out_size > convert_output_limit) {
                result.status = Status::failed;
                result.message =
                    std::format("converted file is {} bytes, beyond the 16 MiB RPF7 resource limit", out_size);
            } else {
                result.bytes.assign(out, out + static_cast<std::size_t>(out_size));
                result.status = Status::converted;
            }
        } else if (out)
            loaded.release(out);
    }
    error[error_capacity - 1] = 0;
    std::string message(error);
    if (status == SL_CONVERT_CONVERTED) {
        if (result.status == Status::converted)
            if (auto problem = output_problem(result.bytes, extension, enhanced); !problem.empty()) {
                result.status = Status::failed;
                result.message = std::move(problem);
                result.bytes.clear();
            }
    } else if (status == SL_CONVERT_UNCHANGED) {
        // A Legacy-versioned file the bridge leaves alone was not converted (YPT, for one); a shared_version file is
        // already the target edition (or has no edition-specific layout).
        const bool shared = shared_version(extension);
        result.status = shared ? Status::unchanged : Status::failed;
        result.message =
            shared ? message
                   : "not converted: " + (message.empty() ? std::string("the bridge left it unchanged") : message);
    } else {
        result.status = Status::failed;
        result.message = status == SL_CONVERT_ERROR
                             ? (message.empty() ? std::string("the bridge reported an error") : message)
                             : std::format("the bridge returned unknown status {}", status);
    }
    return remember(key, std::move(result), elapsed(), label, extension, false);
}
void Converter::finish(ConvertStats& stats) {
    if (stats_.candidates)
        trace_("SL107 CONVERT files={} converted={} cached={} unchanged={} failed={} unavailable={} bridge={} "
               "bridge_ms={}",
               stats_.candidates, stats_.converted, stats_.cached, stats_.unchanged, stats_.failed, stats_.unavailable,
               stats_.bridge, stats_.bridge_us / 1000);
    stats = stats_;
}
}  // namespace sandloader
