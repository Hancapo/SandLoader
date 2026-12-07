#include "sandloader/package_state.hpp"
#include "sandloader/raw_io.hpp"
#include "sandloader/cache.hpp"
#include <algorithm>
#include <cstring>
#include <set>

namespace sandloader {
namespace {
std::string relative_path(std::string_view input) {
    if (input.empty() || input.front() == '/' || input.front() == '\\' || input.find(':') != std::string_view::npos ||
        input.find('\0') != std::string_view::npos)
        throw std::runtime_error("package file must be archive-relative");
    auto path = normalize(input);
    for (const auto& part : fs::path(path))
        if (part == ".." || part == ".") throw std::runtime_error("invalid package path component");
    return path;
}
std::uint32_t word(const Bytes& bytes, std::size_t at) {
    std::uint32_t value;
    std::memcpy(&value, bytes.data() + at, 4);
    return value;
}
Toc bounded_toc(ArchiveFile& file, std::uint64_t base, std::uint64_t available, const std::string& path,
                std::uint64_t source_length, const Crypto& crypto) {
    if (base > file.size() || available > file.size() - base || available < 16)
        throw std::runtime_error("package TOC outside archive: " + path);
    auto header = file.read(base, 16);
    auto count = word(header, 4), names = word(header, 8);
    if (word(header, 0) != rpf_magic || !count || count > 1000000 || std::uint64_t(count) * 16 + names > available - 16)
        throw std::runtime_error("invalid package TOC bounds: " + path);
    return read_toc(file, base, &crypto, fs::path(path).filename().string(), source_length);
}
void bounded_entry(const Entry& entry, std::uint64_t length) {
    if (entry.kind != EntryKind::binary || entry.offset() > length || entry.length() > length - entry.offset())
        throw std::runtime_error(
            std::format("package file outside binary archive bounds: kind={} offset={} bytes={} archive_bytes={}",
                        static_cast<int>(entry.kind), entry.offset(), entry.length(), length));
}
struct Node {
    std::uint64_t base, length;
    Toc toc;
};
Node child(ArchiveFile& file, const Node& parent, const Entry& entry, const std::string& path, const Crypto& crypto) {
    bounded_entry(entry, parent.length);
    if (entry.stored || entry.encrypted) throw std::runtime_error("nested archive is compressed or encrypted: " + path);
    auto base = parent.base + entry.offset();
    return {base, entry.length(), bounded_toc(file, base, entry.length(), path, entry.length(), crypto)};
}
}  // namespace
PackageReader::PackageReader(fs::path root, const Discovery& discovery, const BuildResult& build, const Crypto& crypto)
    : root_(std::move(root)), discovery_(discovery), build_(build), crypto_(crypto) {
    RawFileScope raw_io;
    if (!build.failed_archives.empty()) throw std::runtime_error("cannot read a rejected package generation");
    if (!build.patched_cache.empty()) {
        original_cache_ = read_loose(root_ / "rpf.cache");
        validate_cache_header(original_cache_);
        cache_ = std::make_unique<ArchiveFile>(build.patched_cache);
    }
}
std::optional<Bytes> PackageReader::read(std::string_view input, std::size_t limit) {
    RawFileScope raw_io;
    return read_impl(input, limit, nullptr);
}
std::optional<Bytes> PackageReader::read_impl(std::string_view input, std::size_t limit, Toc* archive_toc) {
    auto path = relative_path(input);
    auto file_record = classify({}, path);
    if (file_record.archive_path.empty()) throw std::runtime_error("package file has no RPF archive");
    if (archive_toc && !file_record.inner_path.empty())
        throw std::runtime_error("standalone export requires an archive path");
    auto chain = archive_segments(file_record.archive_path);
    if (chain.size() > 32) throw std::runtime_error("package archive nesting exceeds 32");
    auto outer = chain.front();
    auto physical = root_ / outer;
    for (const auto& record : discovery_.overrides)
        if (record.relative_path == outer && record.inner_path.empty()) physical = record.disk_path;
    if (auto loose = build_.loose_dlc.find(outer); loose != build_.loose_dlc.end()) physical = loose->second;
    // What the game was served: the NG-rebuilt archive, or the stock file instead of a withheld one.
    if (auto rebuilt = build_.rebuilt.find(outer); rebuilt != build_.rebuilt.end())
        physical = rebuilt->second;
    else if (std::find(build_.withheld.begin(), build_.withheld.end(), outer) != build_.withheld.end())
        physical = root_ / outer;
    if (!fs::exists(physical)) return std::nullopt;
    auto patch =
        std::find_if(build_.patches.begin(), build_.patches.end(), [&](const auto& p) { return p.path == outer; });
    ArchiveFile file(physical, patch == build_.patches.end() ? nullptr : &*patch);
    if (path == outer && !archive_toc) {
        if (file.size() > limit) throw std::runtime_error("package file exceeds snapshot limit");
        return file.read(0, static_cast<std::size_t>(file.size()));
    }
    std::unique_ptr<ArchiveFile> stock;
    std::optional<Node> old;
    if (cache_ && fs::exists(root_ / outer)) {
        stock = std::make_unique<ArchiveFile>(root_ / outer);
        old = Node{0, stock->size(), bounded_toc(*stock, 0, stock->size(), outer, stock->size(), crypto_)};
    }
    auto toc = [&](std::uint64_t base, std::uint64_t length, const std::string& name) {
        if (cache_ && old && old->length >= 80) {
            // Locate against the original signature; the composed cache's bytes have changed.
            auto header = find_cached_toc(original_cache_, stock->read(old->base + 16, 64));
            if (header) {
                auto room = cached_toc_room(original_cache_, *header,
                                            16 + old->toc.entries.size() * 16 + old->toc.names.size());
                return bounded_toc(*cache_, *header, room, name, length, crypto_);
            }
        }
        return bounded_toc(file, base, length, name, length, crypto_);
    };
    Node current{0, file.size(), toc(0, file.size(), outer)};
    auto archive_path = outer;
    for (std::size_t i = 1; i < chain.size(); ++i) {
        const auto& inner = chain[i];
        archive_path += "/" + inner;
        auto index = current.toc.find(inner);
        if (!index) return std::nullopt;
        const auto entry = current.toc.entries[*index];
        bounded_entry(entry, current.length);
        if (path == archive_path && !archive_toc) {
            if (entry.size > limit) throw std::runtime_error("package file exceeds snapshot limit");
            return read_binary(file, current.toc, *index, current.base, &crypto_);
        }
        if (entry.stored || entry.encrypted)
            throw std::runtime_error("nested package archive must be uncompressed and unencrypted");
        if (old) {
            auto old_index = old->toc.find(inner);
            if (old_index)
                old = child(*stock, *old, old->toc.entries[*old_index], archive_path, crypto_);
            else
                old.reset();
        }
        auto base = current.base + entry.offset();
        current = {base, entry.length(), toc(base, entry.length(), archive_path)};
    }
    if (archive_toc) {
        if (current.length > limit) throw std::runtime_error("package archive exceeds snapshot limit");
        *archive_toc = std::move(current.toc);
        return file.read(current.base, static_cast<std::size_t>(current.length));
    }
    auto index = current.toc.find(file_record.inner_path);
    if (!index) return std::nullopt;
    const auto& entry = current.toc.entries[*index];
    bounded_entry(entry, current.length);
    if (entry.size > limit) throw std::runtime_error("package file exceeds snapshot limit");
    return read_binary(file, current.toc, *index, current.base, &crypto_);
}
std::optional<Bytes> PackageReader::standalone_archive(std::string_view input, std::size_t limit) {
    RawFileScope raw_io;
    return standalone_archive_impl(relative_path(input), std::min<std::size_t>(limit, UINT32_MAX), 0);
}
std::optional<Bytes> PackageReader::standalone_archive_impl(std::string_view path, std::size_t limit, unsigned depth) {
    if (depth >= 32) throw std::runtime_error("standalone archive nesting exceeds 32");
    Toc toc;
    auto bytes = read_impl(path, limit, &toc);
    if (!bytes) return std::nullopt;
    auto& blob = *bytes;
    auto original_size = blob.size();
    std::uint64_t first = original_size;
    for (const auto& entry : toc.entries)
        if (entry.kind != EntryKind::directory) {
            if (entry.offset() > original_size) throw std::runtime_error("standalone entry offset exceeds archive");
            auto prefix = std::span<const std::uint8_t>(blob).subspan(static_cast<std::size_t>(entry.offset()));
            auto length = stored_length(entry, prefix);
            if (length > original_size - entry.offset()) throw std::runtime_error("standalone payload exceeds archive");
            if (length) {
                if (!entry.blocks) throw std::runtime_error("standalone payload overlaps archive header");
                first = std::min(first, entry.offset());
            }
        }
    // Directory traversal preserves names and entry indices, including opaque resource payloads.
    auto paths = toc.paths();
    for (std::size_t i = 1; i < paths.size(); ++i) {
        const auto& inner = paths[i];
        auto& entry = toc.entries[i];
        if (entry.kind != EntryKind::directory && lower_ascii(inner).ends_with(".rpf")) {
            if (entry.kind != EntryKind::binary || entry.stored || entry.encrypted)
                throw std::runtime_error("standalone nested RPF must be an uncompressed, unencrypted binary");
            auto child = standalone_archive_impl(std::string(path) + "/" + inner, limit, depth + 1);
            if (!child) throw std::runtime_error("standalone nested archive disappeared");
            if (child->size() == entry.size && std::equal(child->begin(), child->end(), blob.begin() + entry.offset()))
                continue;
            auto at = align_sector(blob.size());
            auto end = align_sector(at + child->size());
            if (end > limit || at / 512 >= 0x7fffff)
                throw std::runtime_error("standalone archive exceeds snapshot limit");
            blob.resize(static_cast<std::size_t>(end));
            std::copy(child->begin(), child->end(), blob.begin() + at);
            entry.blocks = static_cast<std::uint32_t>(at / 512);
            entry.size = static_cast<std::uint32_t>(child->size());
        }
    }
    toc.names.resize((toc.names.size() + 15) & ~std::size_t{15});
    auto header_size = 16 + toc.entries.size() * 16 + toc.names.size();
    auto delta = header_size > first ? align_sector(header_size) - first : 0;
    if (delta % 512 || delta > limit || blob.size() > limit - delta)
        throw std::runtime_error("standalone TOC exceeds snapshot limit");
    if (delta) {
        auto previous = blob.size();
        blob.resize(previous + static_cast<std::size_t>(delta));
        std::memmove(blob.data() + first + delta, blob.data() + first, previous - static_cast<std::size_t>(first));
        for (auto& entry : toc.entries)
            if (entry.kind != EntryKind::directory && entry.blocks) {
                auto blocks = std::uint64_t(entry.blocks) + delta / 512;
                if (blocks >= 0x7fffff) throw std::runtime_error("standalone archive sector overflow");
                entry.blocks = static_cast<std::uint32_t>(blocks);
            }
    }
    toc.source_length = blob.size();
    // The immutable blob can have any filename; NG TOC keys depend on the archive name.
    toc.encryption = rpf_open;
    auto header = encode_toc(toc);
    if (header.size() > blob.size()) throw std::runtime_error("standalone TOC exceeds archive");
    std::copy(header.begin(), header.end(), blob.begin());
    return bytes;
}
std::optional<PackageFile> PackageReader::read_first(std::span<const std::string> paths, std::size_t limit) {
    RawFileScope raw_io;
    for (const auto& candidate : paths) {
        auto path = relative_path(candidate);
        std::optional<Bytes> bytes;
        if (classify({}, path).archive_path.empty()) {
            auto physical = root_ / path;
            if (!fs::exists(physical)) continue;
            if (!fs::is_regular_file(physical))
                throw std::runtime_error("native loose file candidate is not a regular file: " + path);
            ArchiveFile file(physical);
            if (file.size() > limit) throw std::runtime_error("native loose file exceeds snapshot limit: " + path);
            bytes = file.read(0, static_cast<std::size_t>(file.size()));
        } else
            bytes = path.ends_with(".rpf") ? standalone_archive(path, limit) : read(path, limit);
        if (bytes) return PackageFile{std::move(path), std::move(*bytes)};
    }
    return std::nullopt;
}
}  // namespace sandloader
