#pragma once
#include "loader.hpp"
#include <array>
#include <fstream>

namespace sandloader {
class Crypto;
constexpr std::uint32_t rpf_magic = 0x52504637;
constexpr std::uint32_t rpf_open = 0x4e45504f;
enum class EntryKind { directory, binary, resource };
struct Entry {
    EntryKind kind = EntryKind::binary;
    std::uint32_t name = 0, first = 0, count = 0, stored = 0, blocks = 0;
    std::uint32_t size = 0, encrypted = 0, system_flags = 0, graphics_flags = 0;
    bool operator==(const Entry&) const = default;
    std::uint64_t offset() const { return std::uint64_t(blocks) * 512; }
    std::uint64_t length() const { return kind == EntryKind::binary && !stored ? size : stored; }
};
struct Toc {
    std::uint32_t encryption = rpf_open;
    std::string source_name;
    std::uint64_t source_length = 0;
    std::vector<Entry> entries;
    Bytes names;
    std::string name(std::size_t index) const;
    // Archive-relative paths indexed by entry; unreachable entries remain empty.
    std::vector<std::string> paths() const;
    std::optional<std::size_t> find(std::string_view path) const;
};
class ArchiveFile {
public:
    // A package-composed view must remain alive and immutable for this reader's lifetime.
    explicit ArchiveFile(const fs::path&, const ArchivePatch* view = nullptr);
    Bytes read(std::uint64_t offset, std::size_t count);
    std::uint64_t size() const { return size_; }
    std::string name() const { return name_; }

private:
    std::ifstream stream_;
    std::uint64_t size_ = 0, physical_size_ = 0;
    std::string name_;
    const ArchivePatch* view_ = nullptr;
};
std::uint64_t align_sector(std::uint64_t value);
Toc read_toc(ArchiveFile&, std::uint64_t base, const Crypto* = nullptr, std::string name = {},
             std::optional<std::uint64_t> length = std::nullopt);
Bytes encode_toc(const Toc&, const Crypto* = nullptr);
Bytes deflate_raw(std::span<const std::uint8_t>);
// Codec versions and parameters behind deflate_raw; part of every persistent build-cache key.
std::string_view deflate_identity();
Bytes inflate_raw(std::span<const std::uint8_t>, std::size_t expected);
Bytes read_binary(ArchiveFile&, const Toc&, std::size_t index, std::uint64_t base = 0, const Crypto* = nullptr);
std::uint64_t stored_length(const Entry&, std::span<const std::uint8_t> resource_header = {});
// RSC7 version a resource extension (".ytd", ...) must already have for this generation; 0 when not version-gated.
unsigned resource_version(std::string_view extension, bool enhanced);
Bytes read_loose(const fs::path&);
}  // namespace sandloader
