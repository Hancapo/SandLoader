#include "sandloader/build_cache.hpp"
#include "sandloader/cache.hpp"
#include "sandloader/settings.hpp"
#include <atomic>
#include <cstring>

namespace sandloader {
namespace {
constexpr char entry_magic[8] = {'S', 'L', 'B', 'C', 'A', 'C', 'H', 'E'};
constexpr std::size_t header_size = 128, key_offset = 16, key_size = 64, payload_size_offset = 80, cost_offset = 88,
                      digest_offset = 96;
// Larger prepared payloads cannot exist: RPF stored lengths are 24-bit.
constexpr std::uint64_t payload_limit = 0x1000000;
std::atomic<unsigned> temporary_counter{0};
void put64(std::uint8_t* at, std::uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) at[i] = static_cast<std::uint8_t>(value >> (8 * i));
}
std::uint64_t get64(const std::uint8_t* at) {
    std::uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i) value |= std::uint64_t(at[i]) << (8 * i);
    return value;
}
void add_u64(Sha256& hash, std::uint64_t value) {
    std::uint8_t bytes[8];
    put64(bytes, value);
    hash.add(bytes);
}
void add_text(Sha256& hash, std::string_view text) {
    add_u64(hash, text.size());
    hash.add({reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
}
bool raw_digest(std::string_view text, std::uint8_t* out) {
    if (text.size() != 64) return false;
    auto digit = [](char c) -> int {
        return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    };
    for (std::size_t i = 0; i < 32; ++i) {
        auto high = digit(text[2 * i]), low = digit(text[2 * i + 1]);
        if (high < 0 || low < 0) return false;
        out[i] = static_cast<std::uint8_t>(high << 4 | low);
    }
    return true;
}
struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    ~Handle() {
        if (value != INVALID_HANDLE_VALUE) CloseHandle(value);
    }
};
}  // namespace

BuildCacheOptions build_cache_options(const fs::path& ini) {
    BuildCacheOptions options;
    std::error_code ec;
    auto absolute = fs::absolute(ini, ec);
    // Relative profile paths would search the Windows directory; an unreadable path keeps the default.
    if (ec || absolute.empty()) return options;
    try {
        // Same strict switch parsing as the loader settings; an invalid value keeps the default (reported as SL090 at startup).
        if (auto text = settings::read(absolute, L"Cache", L"Persistent"))
            if (auto value = settings::parse_bool(*text)) options.enabled = *value;
    } catch (const std::exception&) {}
    options.convert.enabled = settings::read_bool(absolute, &settings::Settings::convert_legacy_assets);
    options.convert.library = layout::converter(absolute.parent_path());
    // [Loader] RebuildOpenArchives=0: every archive is served as it is.
    if (!settings::read_bool(absolute, &settings::Settings::rebuild_open_archives))
        options.rebuild_wanted = [](const Override&, std::string_view) { return false; };
    return options;
}

std::string entry_cache_key(const EntryKeyInputs& in) {
    Sha256 hash;
    add_text(hash, "SandLoader prepared entry");
    add_u64(hash, build_cache_format);
    add_text(hash, deflate_identity());
    add_text(hash, in.content_digest);
    add_u64(hash, in.content_size);
    // Only fields that shape the prepared bytes: kind, padding target and NG flag. Names/offsets are copied, not cached.
    add_u64(hash, static_cast<std::uint64_t>(in.original.kind));
    add_u64(hash, in.original.stored);
    add_u64(hash, in.original.encrypted);
    add_text(hash, in.ng_name);
    add_text(hash, in.crypto_identity);
    add_u64(hash, in.enhanced ? 1 : 0);
    return hash.finish();
}

BuildCache::BuildCache(BuildCacheOptions options, fs::path output_root, const Trace& trace)
    : options_(std::move(options)), output_root_(std::move(output_root)), trace_(trace) {}
BuildCache::~BuildCache() = default;

void BuildCache::problem(std::string_view code, const std::string& text) {
    trace_("{} CACHE persistent {}", code, text);
}

bool BuildCache::usable() {
    if (ready_) return *ready_;
    ready_ = false;
    stats_.enabled = options_.enabled;
    if (!options_.enabled) return false;
    try {
        auto directory = options_.directory;
        if (directory.empty())
            directory = (options_.read_only ? patch_directory_candidates(output_root_).front()
                                            : select_patch_directory(output_root_)) /
                        "buildcache";
        if (!options_.read_only) fs::create_directories(directory / "entries");
        stats_.directory = directory;
        digests_ = std::make_unique<DigestCache>(directory / "digests.v1");
        ready_ = true;
    } catch (const std::exception& e) { problem("SL290", std::string("disabled for this build: ") + e.what()); }
    return *ready_;
}
std::optional<VerifiedFile> BuildCache::content(const fs::path& path) {
    if (!usable()) return std::nullopt;
    try {
        return digests_->verify(path);
    } catch (const std::exception&) { return std::nullopt; }
}
void BuildCache::forget(const fs::path& path) {
    if (digests_) digests_->forget(path);
}
const std::string& BuildCache::crypto_identity(const Crypto& crypto) {
    if (!crypto_identity_) crypto_identity_ = crypto.material_digest();
    return *crypto_identity_;
}
fs::path BuildCache::entry_path(const std::string& key) const {
    return stats_.directory / "entries" / key.substr(0, 2) / (key + ".bin");
}
std::optional<Bytes> BuildCache::lookup(const std::string& key) {
    if (!usable()) return std::nullopt;
    auto path = entry_path(key);
    Bytes bytes;
    {
        // FILE_SHARE_DELETE lets a concurrent writer rename a fresh entry over this one while it is read.
        Handle file{CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr)};
        if (file.value == INVALID_HANDLE_VALUE) {
            ++stats_.misses;
            return std::nullopt;
        }
        LARGE_INTEGER size{};
        if (GetFileSizeEx(file.value, &size) && size.QuadPart >= 0 &&
            std::uint64_t(size.QuadPart) <= header_size + payload_limit) {
            bytes.resize(static_cast<std::size_t>(size.QuadPart));
            DWORD got = 0;
            if (!ReadFile(file.value, bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr) ||
                got != bytes.size())
                bytes.clear();
        }
    }
    const char* reason = nullptr;
    std::uint8_t expected[32]{};
    if (bytes.size() < header_size)
        reason = "truncated header";
    else if (std::memcmp(bytes.data(), entry_magic, 8))
        reason = "bad magic";
    else if (get64(bytes.data() + 8) != (std::uint64_t(header_size) << 32 | build_cache_format))
        reason = "format mismatch";
    else if (std::string_view(reinterpret_cast<const char*>(bytes.data() + key_offset), key_size) != key)
        reason = "key mismatch";
    else if (get64(bytes.data() + payload_size_offset) != bytes.size() - header_size)
        reason = "truncated payload";
    else if (!raw_digest(sha256(std::span(bytes).subspan(header_size)), expected) ||
             std::memcmp(expected, bytes.data() + digest_offset, 32))
        reason = "payload digest mismatch";
    if (reason) {
        ++stats_.rejected;
        ++stats_.misses;
        problem("SL291", std::format("entry rejected ({}), rebuilding: {}", reason, trace_path(path)));
        if (!options_.read_only) {
            std::error_code ignored;
            fs::remove(path, ignored);
        }
        return std::nullopt;
    }
    ++stats_.hits;
    stats_.saved_us += get64(bytes.data() + cost_offset);
    return Bytes(bytes.begin() + header_size, bytes.end());
}
void BuildCache::store(const std::string& key, const Bytes& payload, std::chrono::microseconds cost) {
    if (options_.read_only || !usable() || payload.size() > payload_limit || key.size() != key_size) return;
    auto path = entry_path(key);
    auto temporary = path;
    temporary +=
        std::format(L".{}-{}-{}.tmp", GetCurrentProcessId(), GetCurrentThreadId(), temporary_counter.fetch_add(1));
    try {
        Bytes header(header_size, 0);
        std::memcpy(header.data(), entry_magic, 8);
        put64(header.data() + 8, std::uint64_t(header_size) << 32 | build_cache_format);
        std::memcpy(header.data() + key_offset, key.data(), key_size);
        put64(header.data() + payload_size_offset, payload.size());
        put64(header.data() + cost_offset, static_cast<std::uint64_t>(std::max<std::int64_t>(cost.count(), 0)));
        if (!raw_digest(sha256(payload), header.data() + digest_offset)) throw std::runtime_error("digest failed");
        fs::create_directories(path.parent_path());
        {
            Handle file{
                CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)};
            if (file.value == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot create temporary entry");
            DWORD wrote = 0;
            if (!WriteFile(file.value, header.data(), static_cast<DWORD>(header.size()), &wrote, nullptr) ||
                wrote != header.size() ||
                !WriteFile(file.value, payload.data(), static_cast<DWORD>(payload.size()), &wrote, nullptr) ||
                wrote != payload.size())
                throw std::runtime_error("cannot write temporary entry");
        }
        // Identical keys always carry identical bytes, so whichever concurrent rename lands last is correct.
        if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
            throw std::runtime_error(std::format("cannot publish entry (error {})", GetLastError()));
        ++stats_.stored;
    } catch (const std::exception& e) {
        std::error_code ignored;
        fs::remove(temporary, ignored);
        if (!write_failures_++) problem("SL292", std::string("write failed, continuing uncached: ") + e.what());
    }
}
void BuildCache::finish(BuildCacheStats& stats) {
    if (!ready_) return;  // No cacheable entry was prepared.
    if (digests_) {
        stats_.digests_reused = digests_->hits();
        stats_.digests_hashed = digests_->misses();
        if (!options_.read_only) {
            try {
                digests_->save();
            } catch (const std::exception& e) { problem("SL293", std::string("digest store not saved: ") + e.what()); }
        }
    }
    stats = stats_;
    if (!options_.enabled) {
        trace_("SL201 CACHE persistent=off ([Cache] Persistent=0); every override is rebuilt");
        return;
    }
    if (!*ready_) return;
    auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started_).count();
    trace_("SL200 CACHE persistent hits={} misses={} stored={} rejected={} digests_reused={} digests_hashed={} "
           "saved_ms={} build_ms={} dir={}",
           stats_.hits, stats_.misses, stats_.stored, stats_.rejected, stats_.digests_reused, stats_.digests_hashed,
           stats_.saved_us / 1000, elapsed, trace_path(stats_.directory));
}
}  // namespace sandloader
