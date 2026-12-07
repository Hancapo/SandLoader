#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <windows.h>

namespace sandloader {
// Ported from the RDR2 edition (src/file_identity.*).
// Content identity of an open file: volume, 128-bit file ID, size, write/change times and change-journal USN (0 when
// the volume keeps no journal). Any write changes the times and the USN; a replaced file changes the ID.
struct FileIdentity {
    std::uint64_t volume = 0;
    std::array<std::uint8_t, 16> file_id{};
    std::uint64_t size = 0;
    std::int64_t write_time = 0, change_time = 0, usn = 0;
    bool operator==(const FileIdentity&) const = default;
};
FileIdentity file_identity(HANDLE file);
// Incremental SHA-256 (CNG); finish returns lowercase hex.
class Sha256 {
public:
    Sha256();
    ~Sha256();
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;
    void add(std::span<const std::uint8_t> bytes);
    std::string finish();

private:
    void* algorithm_ = nullptr;
    void* hash_ = nullptr;
};
std::string sha256(std::span<const std::uint8_t> bytes);
std::string file_sha256(const std::filesystem::path& path);

struct VerifiedFile {
    FileIdentity identity;
    std::string digest;
};
// Persistent SHA-256 store keyed by absolute path and FileIdentity. A stored digest is reused only when the identity is
// unchanged and either its change-journal USN is nonzero (any later write changes it) or the file was last written more
// than two seconds before the digest was recorded, so a write within one timestamp tick of a hash is rehashed. Thread-safe.
class DigestCache {
public:
    DigestCache() = default;
    explicit DigestCache(std::filesystem::path store);
    VerifiedFile verify(const std::filesystem::path& path);
    // Drops a path whose content was found to differ from its recorded digest.
    void forget(const std::filesystem::path& path);
    // Atomically replaces the store (unique temporary + rename); no-op without a store path or changes.
    void save() const;
    std::size_t hits() const {
        std::lock_guard lock(mutex_);
        return hits_;
    }
    std::size_t misses() const {
        std::lock_guard lock(mutex_);
        return misses_;
    }

private:
    struct Entry {
        FileIdentity identity;
        std::string digest;
        std::int64_t recorded = 0;
    };
    std::filesystem::path store_;
    mutable std::mutex mutex_;
    std::unordered_map<std::wstring, Entry> entries_;
    std::size_t hits_ = 0, misses_ = 0;
    bool dirty_ = false;
};
}  // namespace sandloader
