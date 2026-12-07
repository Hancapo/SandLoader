#pragma once
#include "crypto.hpp"
#include "rpf.hpp"
#include <memory>

namespace sandloader {
// Re-resolve a candidate snapshot after changing package enabled states.
Discovery resolve_package_state(Discovery state);
struct PackageFile {
    std::string archive_path;
    Bytes bytes;
};
// Discovery, build and crypto must outlive this reader and remain immutable.
class PackageReader {
    fs::path root_;
    const Discovery& discovery_;
    const BuildResult& build_;
    const Crypto& crypto_;
    Bytes original_cache_;
    std::unique_ptr<ArchiveFile> cache_;
    std::optional<Bytes> read_impl(std::string_view, std::size_t, Toc* archive_toc);
    std::optional<Bytes> standalone_archive_impl(std::string_view, std::size_t, unsigned depth);

public:
    PackageReader(fs::path root, const Discovery&, const BuildResult&, const Crypto&);
    std::optional<Bytes> read(std::string_view path, std::size_t limit = 128 * 1024 * 1024);
    // Includes cache-only TOCs and recursively relocates rebuilt descendants.
    // Exports OPEN directory tables for arbitrary cache filenames; asset payloads stay opaque.
    std::optional<Bytes> standalone_archive(std::string_view path, std::size_t limit = 128 * 1024 * 1024);
    // Game-relative archive/loose paths, highest priority first. Whole RPFs are made standalone.
    std::optional<PackageFile> read_first(std::span<const std::string> paths, std::size_t limit = 128 * 1024 * 1024);
};
}  // namespace sandloader
