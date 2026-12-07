// Inspection and NG rebuild of packed whole archives for Enhanced (OPEN, plain, AES or mis-keyed tables).
#include "loose_dlc_internal.hpp"
#include "sandloader/convert.hpp"

namespace sandloader {
using namespace loose_dlc_detail;

// ---- packed archives rebuilt for Enhanced -------------------------------------------------------------------------
namespace {
// One archive of a mod's packed archive: the root or a nested <name>.rpf entry, decoded the way it was written.
struct Level {
    std::uint64_t base = 0, length = 0;
    std::string name, path;              // served leaf; archive-relative path ("" for the root), for messages
    std::size_t entry = 0;               // its entry in the parent
    std::uint32_t encryption = 0;        // table encryption as stored
    Toc toc;                             // decoded tables
    std::vector<std::uint64_t> lengths;  // payload length of each entry (0: directory or empty)
    std::string problem;                 // why its own tables need rebuilding; empty: readable as served
    std::vector<Level> children;         // nested archives, in entry order
    bool opaque = false;  // AES/NG tables without that material, or another tag: not inspected (served as before)
};
std::string where(const Level& level) { return level.path.empty() ? std::string("archive") : level.path; }
std::string extension_of(std::string_view name) {
    auto dot = name.rfind('.');
    return dot == std::string_view::npos ? std::string{} : lower_ascii(name.substr(dot));
}
// FiveFury.NET's rule (Rpf/RpfReader.cs, RpfWriter.cs): a compressed binary with a nonzero encryption word, or a .ysc
// resource, has its payload encrypted with the archive's table encryption, keyed by its name and size (the stored size
// for resources). Every other payload is plain whatever the tables use.
bool payload_encrypted(const Entry& entry, std::string_view name) {
    return entry.kind == EntryKind::resource ? lower_ascii(name).ends_with(".ysc") : entry.stored && entry.encrypted;
}
std::uint64_t payload_key_length(const Entry& entry) {
    return entry.kind == EntryKind::resource ? entry.stored : entry.size;
}
// RSC7 version of a resource payload. A large resource (stored size 0xFFFFFF) keeps its real size in header bytes 2, 5, 7
// and 14 (stored_length), so only bytes 4 and 6 of its version remain.
std::uint32_t header_version(const Entry& entry, std::span<const std::uint8_t> header) {
    return entry.stored == 0xffffff ? std::uint32_t(header[4]) | std::uint32_t(header[6]) << 16 : u32(header, 4);
}
// Structure and bounds of decoded tables; the payload length of each entry. Anything a wrong key or a damaged file
// produces throws.
std::vector<std::uint64_t> payload_lengths(ArchiveFile& file, std::uint64_t base, std::uint64_t length,
                                           const Toc& toc) {
    (void)toc.paths();
    const auto data = 16 + toc.entries.size() * 16 + toc.names.size();
    std::vector<std::uint64_t> lengths(toc.entries.size());
    for (std::size_t i = 1; i < toc.entries.size(); ++i) {
        const auto& entry = toc.entries[i];
        if (entry.kind == EntryKind::directory) continue;
        const auto offset = entry.offset();
        auto bytes = entry.length();
        if (entry.kind == EntryKind::resource && entry.stored == 0xffffff) {
            if (offset > length || length - offset < 16)
                throw std::runtime_error("large resource header outside the archive: " + toc.name(i));
            bytes = stored_length(entry, file.read(base + offset, 16));
        }
        if (entry.kind == EntryKind::resource && bytes < 16)
            throw std::runtime_error("resource shorter than its RSC7 header: " + toc.name(i));
        if (bytes && (offset < data || offset > length || bytes > length - offset))
            throw std::runtime_error("entry payload outside the archive: " + toc.name(i));
        lengths[i] = bytes;
    }
    return lengths;
}
Level read_level(ArchiveFile& file, std::uint64_t base, std::uint64_t length, std::string name, std::string path,
                 const Crypto& crypto, unsigned depth) {
    Level level;
    level.base = base;
    level.length = length;
    level.name = std::move(name);
    level.path = std::move(path);
    if (depth > max_nesting) throw std::runtime_error("archive nesting exceeds 32 levels: " + where(level));
    if (length < 16 || base > file.size() || length > file.size() - base)
        throw std::runtime_error(where(level) + " lies outside its file");
    auto header = file.read(base, 16);
    const auto count = u32(header, 4), names = u32(header, 8);
    if (u32(header, 0) != rpf_magic) throw std::runtime_error(where(level) + " is not an RPF7 archive");
    if (!count || count > 1000000 || 16 + std::uint64_t(count) * 16 + names > length)
        throw std::runtime_error(where(level) + ": tables exceed the archive");
    level.encryption = u32(header, 12);
    // Without the material its tables cannot be checked; the game reads them with its own keys as it always did.
    if ((level.encryption == rpf_aes && !crypto.has_aes()) || (level.encryption == rpf_ng && !crypto.has_ng())) {
        level.opaque = true;
        return level;
    }
    std::string failure;
    auto decode = [&](std::uint64_t key_length) {
        try {
            level.toc = read_toc(file, base, &crypto, level.name, key_length);
            level.toc.source_length = length;
            level.lengths = payload_lengths(file, base, length, level.toc);
            return true;
        } catch (const std::exception& e) {
            failure = e.what();
            return false;
        }
    };
    if (level.encryption == 0 || level.encryption == rpf_open) {
        if (!decode(length)) throw std::runtime_error(where(level) + ": unreadable tables: " + failure);
        level.problem = level.encryption ? "OPEN tables" : "unencrypted tables";
    } else if (level.encryption == rpf_aes) {
        // Enhanced NG-decrypts every entry table whatever the tag (0x10FF08), so AES entries come out scrambled.
        if (!decode(length)) throw std::runtime_error(where(level) + ": unreadable AES tables: " + failure);
        level.problem = "AES tables";
    } else if (level.encryption == rpf_ng) {
        if (!decode(length)) {
            // The key slot is (name hash + length + 61) mod 101: another name or size selects one of the other 100.
            auto first = failure;
            bool found = false;
            for (std::uint64_t shift = 1; shift < 101 && !found; ++shift) found = decode(length + shift);
            if (!found)
                throw std::runtime_error(where(level) + ": NG tables do not decode with any key (" + first + ")");
            level.problem = "NG tables keyed for another name or size";
        }
    } else {
        // Another tag (the game also accepts AES variants 0x0FFFFFF5/0x0FFFFFF1): not ours to judge; served as before.
        level.opaque = true;
        return level;
    }
    // Nested archives: uncompressed <name>.rpf binaries holding an RPF7 header; anything else is an opaque file.
    const auto paths = level.toc.paths();
    for (std::size_t i = 1; i < level.toc.entries.size(); ++i) {
        const auto& entry = level.toc.entries[i];
        if (entry.kind != EntryKind::binary || entry.stored || level.lengths[i] < 16 ||
            !lower_ascii(paths[i]).ends_with(".rpf"))
            continue;
        if (u32(file.read(base + entry.offset(), 4), 0) != rpf_magic) continue;
        auto child = read_level(file, base + entry.offset(), entry.size, level.toc.name(i),
                                (level.path.empty() ? std::string{} : level.path + "/") + paths[i], crypto, depth + 1);
        child.entry = i;
        level.children.push_back(std::move(child));
    }
    return level;
}
std::string first_problem(const Level& level) {
    if (!level.problem.empty()) return level.path.empty() ? level.problem : level.path + ": " + level.problem;
    for (const auto& child : level.children)
        if (auto found = first_problem(child); !found.empty()) return found;
    return {};
}
void tally(const Level& level, std::size_t& archives, std::size_t& entries) {
    entries += level.toc.entries.size();
    for (const auto& child : level.children) {
        ++archives;
        tally(child, archives, entries);
    }
}
struct Rebuild {
    ArchiveFile& file;
    const fs::path& source;      // the mod's archive: unchanged payloads are copied from it
    const fs::path& spill_path;  // converted or re-encrypted members, written while planning
    Output& spill;
    const Crypto& crypto;
    Converter* converter;
    const std::string& archive;  // the record's archive path (log labels)
    bool keep_unconverted =
        false;  // a member that stays at a Legacy version is kept as it is instead of failing the rebuild
    const Trace& trace;
    std::size_t converted = 0, unconverted = 0;
};
// The same entries (indices, directory ranges, names and name offsets, kinds, sizes and flags), payloads laid out again
// in entry order, and NG tables keyed by the name and size this archive is served under. Nested archives are rebuilt
// the same way, so each one is keyed by its own entry name and new size.
Plan rebuild_plan(const Level& level, Rebuild& r) {
    if (level.opaque)
        throw std::runtime_error(std::format("{}: tables with encryption 0x{:08x} cannot be read ({})", where(level),
                                             level.encryption,
                                             level.encryption == rpf_ng    ? "NG material unavailable"
                                             : level.encryption == rpf_aes ? "AES key unavailable"
                                                                           : "unsupported tag"));
    Toc toc;
    toc.encryption = rpf_ng;
    toc.source_name = level.name;
    toc.entries = level.toc.entries;
    toc.names = level.toc.names;
    toc.names.resize((toc.names.size() + 15) & ~std::size_t(15));
    const auto paths = level.toc.paths();
    Plan result;
    auto offset = align_sector(16 + toc.entries.size() * 16 + toc.names.size());
    std::size_t next_child = 0;
    for (std::size_t i = 1; i < toc.entries.size(); ++i) {
        auto& entry = toc.entries[i];
        if (entry.kind == EntryKind::directory) continue;
        const auto& original = level.toc.entries[i];
        const auto name = level.toc.name(i);
        const auto inner = (level.path.empty() ? std::string{} : level.path + "/") + paths[i];
        const auto label = r.archive + "/" + inner;
        const auto at = level.base + original.offset();
        Payload payload;
        if (next_child < level.children.size() && level.children[next_child].entry == i) {
            result.children.push_back(rebuild_plan(level.children[next_child++], r));
            payload.child = result.children.size() - 1;
            payload.length = result.children.back().length;
            entry.size = narrow32(payload.length, inner);
        } else {
            std::optional<Bytes> bytes;
            const auto length = level.lengths[i];
            const bool encrypted = payload_encrypted(original, name);
            if (original.kind == EntryKind::resource) {
                // Legacy members are converted exactly like an unpacked pack's (build_loose_dlc).
                const auto extension = extension_of(name);
                auto header = r.file.read(at, 16);
                if (r.converter && !encrypted && convert_kind(extension) &&
                    conversion_candidate(extension, header, true)) {
                    auto outcome =
                        r.converter->convert(r.file.read(at, static_cast<std::size_t>(length)), label, extension, true);
                    if (outcome.status == Converter::Status::converted) {
                        bytes = std::move(outcome.bytes);
                        ++r.converted;
                    } else if (!(outcome.status == Converter::Status::unchanged || extension == ".ycd" ||
                                 (outcome.status == Converter::Status::unavailable && usable_unconverted(extension)) ||
                                 (outcome.status == Converter::Status::failed && kept_on_failure(extension)))) {
                        if (!r.keep_unconverted)
                            throw std::runtime_error(
                                std::format("{}: Legacy resource was not converted: {}", inner, outcome.message));
                        ++r.unconverted;
                        r.trace.debug("REBUILT unconverted member={} kept as it is: {}", label, outcome.message);
                    }
                }
                if (bytes) {
                    header.assign(bytes->begin(), bytes->begin() + 16);
                    entry.stored = static_cast<std::uint32_t>(bytes->size());
                    entry.system_flags = u32(header, 8);
                    entry.graphics_flags = u32(header, 12);
                }
                if (auto version = resource_version(extension, true);
                    version && header_version(entry, header) != version) {
                    if (!r.keep_unconverted)
                        throw std::runtime_error(std::format("{}: resource version {} needs conversion (this game "
                                                             "expects {}), which is unavailable for it",
                                                             inner, header_version(entry, header), version));
                    if (!r.converter || !conversion_candidate(extension, header, true)) {
                        ++r.unconverted;
                        r.trace.debug("REBUILT unconverted member={} version={} kept as it is", label,
                                      header_version(entry, header));
                    }
                }
            }
            if (!bytes && encrypted && level.encryption != rpf_ng) {
                // A plain (OPEN) or AES payload the game decrypts with NG once its archive is NG.
                Bytes data = r.file.read(at, static_cast<std::size_t>(length));
                if (level.encryption == rpf_aes)
                    r.crypto.transform(data, rpf_aes, name, payload_key_length(original), false);
                r.crypto.transform(data, rpf_ng, name, payload_key_length(original), true);
                bytes = std::move(data);
            }
            if (bytes) {
                payload.range = &r.spill_path;
                payload.range_offset = r.spill.position();
                payload.length = bytes->size();
                r.spill.write(*bytes);
            } else {
                payload.range = &r.source;
                payload.range_offset = at;
                payload.length = length;
            }
        }
        if (!payload.length) {
            entry.blocks = 0;
            continue;
        }
        entry.blocks = sector(offset);
        payload.offset = offset;
        offset = align_sector(offset + payload.length);
        result.payloads.push_back(payload);
    }
    result.length = narrow32(offset, r.archive + (level.path.empty() ? std::string{} : "/" + level.path));
    toc.source_length = result.length;
    result.header = encode_toc(toc, &r.crypto);
    return result;
}
}  // namespace

namespace {
// A file that is not an RPF7 archive at all is not ours to rebuild (it is served, or rejected, as before).
bool rpf7(ArchiveFile& file) { return file.size() >= 16 && u32(file.read(0, 16), 0) == rpf_magic; }
}  // namespace
std::string rebuild_reason(const fs::path& path, std::string_view leaf, const Crypto& crypto, std::size_t* archives) {
    ArchiveFile file(path);
    if (archives) *archives = 0;
    if (!rpf7(file)) return {};
    auto root = read_level(file, 0, file.size(), std::string(leaf), {}, crypto, 0);
    if (archives) {
        std::size_t entries = 0;
        *archives = 0;
        tally(root, *archives, entries);
    }
    return first_problem(root);
}
std::optional<RebuiltArchive> rebuild_archive(const Override& whole, const fs::path& directory, const Crypto& crypto,
                                              BuildCache& cache, const Trace& trace, Converter* converter,
                                              bool reuse_existing, const std::function<bool(std::string_view)>& wanted,
                                              bool keep_unconverted) {
    if (whole.archive_path.empty() || !whole.inner_path.empty() || !whole.archive_path.ends_with(".rpf"))
        throw std::runtime_error("not a whole-archive record: " + whole.relative_path);
    // The game keys the tables by the name it asked for (the requested leaf), whatever the file is called on disk.
    const auto leaf = fs::path(whole.archive_path).filename();
    ArchiveFile file(whole.disk_path);
    if (!rpf7(file)) {
        trace.debug("REBUILT inspect archive={} source={}: not an RPF7 archive; served as it is", whole.archive_path,
                    trace_path(whole.disk_path));
        return std::nullopt;
    }
    auto root = read_level(file, 0, file.size(), trace_path(leaf), {}, crypto, 0);
    RebuiltArchive result;
    result.reason = first_problem(root);
    trace.debug("REBUILT inspect archive={} source={} bytes={} encryption=0x{:08x} nested_archives={} reason={}",
                whole.archive_path, trace_path(whole.disk_path), file.size(), root.encryption, root.children.size(),
                result.reason.empty() ? "none" : result.reason);
    if (result.reason.empty()) return std::nullopt;
    if (wanted && !wanted(result.reason)) {
        trace.debug("REBUILT declined archive={} reason={}: served as it is", whole.archive_path, result.reason);
        return std::nullopt;
    }
    tally(root, result.archives, result.entries);
    DigestCache local;
    auto input = cache.content(whole.disk_path);
    if (!input) input = local.verify(whole.disk_path);
    if (input->identity.size != file.size())
        throw std::runtime_error(whole.relative_path + " changed while it was inspected");
    Sha256 key_hash;
    add_text(key_hash, "SandLoader rebuilt archive");
    add_u64(key_hash, rebuilt_archive_format);
    add_text(key_hash, whole.archive_path);
    add_u64(key_hash, input->identity.size);
    add_text(key_hash, input->digest);
    add_text(key_hash, cache.crypto_identity(crypto));
    add_text(key_hash, converter ? "convert:" + converter->identity_key() : std::string("no conversion"));
    if (keep_unconverted) add_text(key_hash, "unconverted members kept");
    result.key = key_hash.finish();
    const auto folder = directory / result.key.substr(0, 32);
    result.path = folder / leaf;
    if (cache.usable() || reuse_existing) {
        if (auto meta = read_meta(folder / meta_name, rebuilt_archive_format);
            meta && meta->key == result.key && meta->archive == whole.archive_path) {
            std::error_code ec;
            auto size = fs::file_size(result.path, ec);
            std::optional<VerifiedFile> output;
            if (!ec && size == meta->bytes) {
                try {
                    output = cache.content(result.path);
                    if (!output) output = local.verify(result.path);
                } catch (const std::exception&) { output.reset(); }
            }
            if (output && output->digest == meta->sha256) {
                result.bytes = size;
                result.converted = meta->converted;
                result.unconverted = meta->unconverted;
                result.reused = true;
                trace.debug("REBUILT reuse archive={} key={} path={}", whole.archive_path, result.key,
                            trace_path(result.path));
                return result;
            }
        }
    }
    fs::create_directories(folder);
    std::error_code ignored;
    // A missing record means "not built"; a crash between the two renames below therefore only costs a rebuild.
    fs::remove(folder / meta_name, ignored);
    const auto temp = temporary(result.path), spill_path = temporary(folder / "members.spill");
    Meta meta{result.key, whole.archive_path, {}, 0, 0};
    try {
        Plan layout;
        {
            // Converted and re-encrypted members go to a spill file, so memory holds one member at a time.
            Output spill(spill_path);
            Rebuild state{file,      whole.disk_path,    spill_path,       spill, crypto,
                          converter, whole.archive_path, keep_unconverted, trace};
            layout = rebuild_plan(root, state);
            spill.finish();
            result.converted = state.converted;
            result.unconverted = state.unconverted;
        }
        Output output(temp);
        emit(layout, output, 0);
        if (output.position() != layout.length)
            throw std::runtime_error("rebuilt archive length differs from its layout");
        meta.sha256 = output.finish();
        if (fs::file_size(temp) != layout.length) throw std::runtime_error("rebuilt archive size verification failed");
        if (fs::file_size(whole.disk_path) != input->identity.size)
            throw std::runtime_error(whole.relative_path + " changed while it was rebuilt");
        result.bytes = layout.length;
    } catch (...) {
        fs::remove(temp, ignored);
        fs::remove(spill_path, ignored);
        throw;
    }
    fs::remove(spill_path, ignored);
    publish(temp, result.path);
    meta.bytes = result.bytes;
    meta.converted = result.converted;
    meta.unconverted = result.unconverted;
    record(folder, rebuilt_meta_text(meta), "rebuilt archive");
    trace.debug(
        "REBUILT built archive={} key={} bytes={} nested_archives={} entries={} converted={} unconverted={} sha256={}",
        whole.archive_path, result.key, result.bytes, result.archives, result.entries, result.converted,
        result.unconverted, meta.sha256);
    return result;
}
}  // namespace sandloader
