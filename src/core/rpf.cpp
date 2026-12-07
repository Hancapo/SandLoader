#include "rpf_internal.hpp"
#include "sandloader/crypto.hpp"
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <zlib.h>

namespace sandloader {
namespace rpf_detail {
namespace {
void put32(Bytes& b, std::size_t p, std::uint32_t value) {
    for (unsigned i = 0; i != 4; ++i) b[p + i] = static_cast<std::uint8_t>(value >> (i * 8));
}
}  // namespace
void encode_entry(const Entry& e, Bytes& bytes, std::size_t p) {
    if (e.kind == EntryKind::directory) {
        put32(bytes, p, e.name);
        put32(bytes, p + 4, 0x7fffff00);
        put32(bytes, p + 8, e.first);
        put32(bytes, p + 12, e.count);
    } else {
        if (e.name > UINT16_MAX || e.stored > 0xffffff || e.blocks >= 0x7fffff)
            throw std::runtime_error("RPF packed entry field overflow");
        auto packed = std::uint64_t(e.name) | std::uint64_t(e.stored) << 16 | std::uint64_t(e.blocks) << 40;
        if (e.kind == EntryKind::resource) packed |= std::uint64_t(1) << 63;
        for (unsigned j = 0; j < 8; ++j) bytes[p + j] = static_cast<std::uint8_t>(packed >> (j * 8));
        put32(bytes, p + 8, e.kind == EntryKind::resource ? e.system_flags : e.size);
        put32(bytes, p + 12, e.kind == EntryKind::resource ? e.graphics_flags : e.encrypted);
    }
}
}  // namespace rpf_detail
using namespace rpf_detail;

std::uint64_t align_sector(std::uint64_t value) {
    if (value > UINT64_MAX - 511) throw std::overflow_error("sector alignment overflow");
    return (value + 511) & ~std::uint64_t(511);
}

ArchiveFile::ArchiveFile(const fs::path& path, const ArchivePatch* view)
    : stream_(path, std::ios::binary), name_(path.filename().string()), view_(view) {
    if (!stream_) throw std::runtime_error("cannot open " + path.string());
    stream_.seekg(0, std::ios::end);
    auto length = stream_.tellg();
    if (length < 0) throw std::runtime_error("cannot size " + path.string());
    size_ = physical_size_ = static_cast<std::uint64_t>(length);
    if (view_) {
        if (view_->original_size && view_->original_size != physical_size_)
            throw std::runtime_error("RPF view does not match physical file size");
        size_ = std::max(size_, view_->virtual_size);
        for (const auto& span : view_->spans) {
            if (span.bytes.size() > UINT64_MAX - span.offset) throw std::overflow_error("patch range overflow");
            size_ = std::max(size_, span.offset + span.bytes.size());
        }
    }
}
Bytes ArchiveFile::read(std::uint64_t offset, std::size_t count) {
    if (offset > size_ || count > size_ - offset) throw std::runtime_error("RPF read outside file view");
    Bytes bytes(count);
    auto physical = offset < physical_size_ ? std::min<std::uint64_t>(count, physical_size_ - offset) : 0;
    if (physical) {
        stream_.clear();
        stream_.seekg(static_cast<std::streamoff>(offset));
        if (!stream_.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(physical)))
            throw std::runtime_error("RPF short read");
    }
    // The immutable generation includes every span, independent of live hook read gating.
    if (view_) overlay_read(*view_, offset, bytes, static_cast<std::size_t>(physical), {}, false);
    return bytes;
}
Bytes read_loose(const fs::path& path) {
    ArchiveFile file(path);
    return file.read(0, narrow32(file.size()));
}

std::string Toc::name(std::size_t index) const {
    auto start = entries.at(index).name;
    if (start >= names.size()) throw std::runtime_error("RPF name offset out of bounds");
    auto end = std::find(names.begin() + start, names.end(), 0);
    if (end == names.end()) throw std::runtime_error("RPF unterminated name");
    return {names.begin() + start, end};
}
std::vector<std::string> Toc::paths() const {
    if (entries.empty() || entries[0].kind != EntryKind::directory)
        throw std::runtime_error("RPF root is not a directory");
    std::vector<std::string> result(entries.size());
    std::vector<bool> visited(entries.size());
    visited[0] = true;
    std::vector<std::size_t> pending{0};
    while (!pending.empty()) {
        auto index = pending.back();
        pending.pop_back();
        const auto& dir = entries[index];
        if (dir.first > entries.size() || dir.count > entries.size() - dir.first)
            throw std::runtime_error("RPF directory range out of bounds");
        auto prefix = index ? result[index] + "/" : std::string{};
        for (std::size_t i = dir.first; i < std::size_t(dir.first) + dir.count; ++i) {
            if (visited[i]) throw std::runtime_error("cyclic or shared RPF directory entry");
            visited[i] = true;
            result[i] = prefix + name(i);
            if (entries[i].kind == EntryKind::directory) pending.push_back(i);
        }
    }
    return result;
}
std::optional<std::size_t> Toc::find(std::string_view path) const {
    if (entries.empty()) return std::nullopt;
    std::size_t current = 0, start = 0;
    if (path.empty()) return current;
    while (start < path.size()) {
        const auto& dir = entries[current];
        if (dir.kind != EntryKind::directory || dir.first > entries.size() || dir.count > entries.size() - dir.first)
            return std::nullopt;
        auto end = path.find('/', start);
        if (end == std::string_view::npos) end = path.size();
        std::optional<std::size_t> match;
        for (std::size_t i = dir.first; i < std::size_t(dir.first) + dir.count; ++i)
            if (lower_ascii(name(i)) == path.substr(start, end - start)) {
                match = i;
                break;
            }
        if (!match) return std::nullopt;
        current = *match;
        start = end + 1;
    }
    return current;
}

Toc read_toc(ArchiveFile& file, std::uint64_t base, const Crypto* crypto, std::string name,
             std::optional<std::uint64_t> length) {
    auto header = file.read(base, 16);
    auto count = u32(header, 4), names_length = u32(header, 8), encryption = u32(header, 12);
    if (u32(header, 0) != rpf_magic || !count || count > 1000000) throw std::runtime_error("invalid RPF7 header/count");
    if (encryption && encryption != rpf_open && !crypto)
        throw std::runtime_error("encrypted RPF TOC needs crypto material");
    auto bytes = file.read(base + 16, std::size_t(count) * 16 + names_length);
    Toc toc;
    toc.encryption = encryption;
    toc.source_name = name.empty() ? file.name() : std::move(name);
    toc.source_length = length.value_or(file.size());
    if (crypto) {
        for (auto block :
             {std::span(bytes).first(std::size_t(count) * 16), std::span(bytes).subspan(std::size_t(count) * 16)}) {
            try {
                crypto->transform(block, encryption, toc.source_name, toc.source_length, false);
            } catch (const AesError&) { /* TOC decryption failures are ignored; the parsed TOC decides validity. */
            }
        }
    }
    toc.names.assign(bytes.begin() + std::size_t(count) * 16, bytes.end());
    for (std::size_t i = 0; i < count; ++i) {
        auto p = i * 16;
        Entry e;
        if (u32(bytes, p + 4) == 0x7fffff00) {
            e.kind = EntryKind::directory;
            e.name = u32(bytes, p);
            e.first = u32(bytes, p + 8);
            e.count = u32(bytes, p + 12);
            if (e.first > count || e.count > count - e.first)
                throw std::runtime_error("RPF directory range out of bounds");
        } else {
            e.name = bytes[p] | std::uint32_t(bytes[p + 1]) << 8;
            e.stored = bytes[p + 2] | std::uint32_t(bytes[p + 3]) << 8 | std::uint32_t(bytes[p + 4]) << 16;
            e.blocks = bytes[p + 5] | std::uint32_t(bytes[p + 6]) << 8 | std::uint32_t(bytes[p + 7] & 0x7f) << 16;
            if (bytes[p + 7] & 0x80) {
                e.kind = EntryKind::resource;
                e.system_flags = u32(bytes, p + 8);
                e.graphics_flags = u32(bytes, p + 12);
            } else {
                e.size = u32(bytes, p + 8);
                e.encrypted = u32(bytes, p + 12);
            }
        }
        toc.entries.push_back(e);
        (void)toc.name(i);
    }
    if (toc.entries[0].kind != EntryKind::directory) throw std::runtime_error("RPF root is not a directory");
    return toc;
}

namespace rpf_detail {
Bytes encode_toc_impl(const Toc& toc, const Crypto* crypto, bool ignore_aes_failure) {
    if (toc.encryption && toc.encryption != rpf_open && !crypto)
        throw std::runtime_error("encrypted TOC writing needs crypto material");
    if (toc.entries.empty() || toc.entries.size() > 1000000) throw std::runtime_error("invalid RPF entry count");
    Bytes bytes(16 + toc.entries.size() * 16 + toc.names.size());
    put32(bytes, 0, rpf_magic);
    put32(bytes, 4, narrow32(toc.entries.size()));
    put32(bytes, 8, narrow32(toc.names.size()));
    put32(bytes, 12, toc.encryption);
    for (std::size_t i = 0; i < toc.entries.size(); ++i) encode_entry(toc.entries[i], bytes, 16 + i * 16);
    std::copy(toc.names.begin(), toc.names.end(), bytes.begin() + 16 + toc.entries.size() * 16);
    if (crypto) {
        for (auto block : {std::span(bytes).subspan(16, toc.entries.size() * 16),
                           std::span(bytes).subspan(16 + toc.entries.size() * 16)}) {
            try {
                crypto->transform(block, toc.encryption, toc.source_name, toc.source_length, true);
            } catch (const AesError&) {
                if (!ignore_aes_failure) throw;
            }
        }
    }
    return bytes;
}
}  // namespace rpf_detail
Bytes encode_toc(const Toc& toc, const Crypto* crypto) { return encode_toc_impl(toc, crypto, false); }

Bytes inflate_raw(std::span<const std::uint8_t> input, std::size_t expected) {
    if (input.size() > UINT_MAX || expected >= UINT_MAX) throw std::runtime_error("inflate size too large");
    z_stream stream{};
    if (inflateInit2(&stream, -15) != Z_OK) throw std::runtime_error("inflate initialization failed");
    struct End {
        z_stream* s;
        ~End() { inflateEnd(s); }
    } end{&stream};
    Bytes output(expected + 1);
    stream.next_in = const_cast<Bytef*>(input.data());
    stream.avail_in = static_cast<uInt>(input.size());
    stream.next_out = output.data();
    stream.avail_out = static_cast<uInt>(output.size());
    auto status = inflate(&stream, Z_FINISH);
    if (status != Z_STREAM_END || stream.total_out != expected)
        throw std::runtime_error("invalid deflate payload/decoded size (status=" + std::to_string(status) +
                                 ", produced=" + std::to_string(stream.total_out) +
                                 ", expected=" + std::to_string(expected) + ")");
    output.resize(expected);
    return output;
}
Bytes read_binary(ArchiveFile& file, const Toc& toc, std::size_t index, std::uint64_t base, const Crypto* crypto) {
    const auto& e = toc.entries.at(index);
    if (e.kind != EntryKind::binary) throw std::runtime_error("entry is not binary");
    if (base > UINT64_MAX - e.offset()) throw std::overflow_error("payload offset overflow");
    auto bytes = file.read(base + e.offset(), static_cast<std::size_t>(e.length()));
    if (e.encrypted == 1) {
        if (!crypto) throw std::runtime_error("encrypted binary needs NG material");
        crypto->transform(bytes, rpf_ng, toc.name(index), e.size, false);
    }
    return e.stored ? inflate_raw(bytes, e.size) : bytes;
}
std::uint64_t stored_length(const Entry& entry, std::span<const std::uint8_t> header) {
    if (entry.kind != EntryKind::resource || entry.stored != 0xffffff) return entry.length();
    if (header.size() < 16) throw std::runtime_error("large-resource header is truncated");
    auto length = std::uint32_t(header[7]) | std::uint32_t(header[14]) << 8 | std::uint32_t(header[5]) << 16 |
                  std::uint32_t(header[2]) << 24;
    if (length < 0xffffff) throw std::runtime_error("invalid large-resource size sentinel");
    return length;
}

unsigned resource_version(std::string_view extension, bool enhanced) {
    if (extension == ".ytd") return enhanced ? 5 : 13;
    if (extension == ".ydr" || extension == ".ydd") return enhanced ? 159 : 165;
    if (extension == ".yft") return enhanced ? 171 : 162;
    if (extension == ".ypt") return enhanced ? 71 : 68;
    if (extension == ".ymap" || extension == ".ytyp" || extension == ".ynv") return 2;
    // Collisions and path regions have one version in both editions (the edition is in the content; convert.hpp).
    if (extension == ".ybn") return 43;
    if (extension == ".ynd") return 1;
    return 0;
}
}  // namespace sandloader
