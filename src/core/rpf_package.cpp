// Package-mode composition: archives rebuilt from stock (or a whole replacement) with package files and cached TOCs.
#include "rpf_internal.hpp"
#include "sandloader/cache.hpp"
#include "sandloader/crypto.hpp"
#include <algorithm>
#include <set>

namespace sandloader::rpf_detail {
namespace {
struct ArchiveView {
    ArchiveFile* file;
    std::uint64_t base, length;
};
ArchiveView child_view(ArchiveView parent, const Entry& entry) {
    if (entry.kind != EntryKind::binary || entry.stored || entry.encrypted)
        throw std::runtime_error("nested package archive must be an uncompressed, unencrypted binary");
    if (entry.offset() > parent.length || entry.length() > parent.length - entry.offset())
        throw std::runtime_error("nested package archive exceeds parent bounds");
    return {parent.file, parent.base + entry.offset(), entry.length()};
}
Toc view_toc(ArchiveView view, const std::string& path, const Crypto& crypto) {
    if (view.length < 16) throw std::runtime_error("package archive is shorter than its header");
    auto header = view.file->read(view.base, 16);
    if (16 + std::uint64_t(u32(header, 4)) * 16 + u32(header, 8) > view.length)
        throw std::runtime_error("package archive TOC exceeds archive bounds");
    return read_toc(*view.file, view.base, &crypto, fs::path(path).filename().string(), view.length);
}
const Override* whole_override(const std::vector<const Override*>& mods, const std::string& path) {
    auto found = std::find_if(mods.begin(), mods.end(),
                              [&](const auto* mod) { return mod->archive_path == path && mod->inner_path.empty(); });
    return found == mods.end() ? nullptr : *found;
}

ArchivePatch build_package_node(ArchiveView source, std::optional<ArchiveView> stock, const std::string& path,
                                const std::vector<const Override*>& mods, const Crypto& crypto, bool enhanced,
                                const Bytes& cache, std::vector<PatchSpan>& cache_blocks, bool replaced,
                                const Trace& trace, unsigned depth = 0) {
    if (depth > 32) throw std::runtime_error("package archive nesting exceeds 32 levels");
    auto toc = view_toc(source, path, crypto);
    const auto original = toc;
    auto physical_toc = original;
    std::optional<Toc> stock_toc;
    if (stock && enhanced) stock_toc = view_toc(*stock, path, crypto);
    trace.debug("PACKAGE ARCHIVE path={} depth={} physical_bytes={} entries={} whole_replacement={}", path, depth,
                source.length, toc.entries.size(), replaced);
    ArchivePatch patch{path, {}, source.length, source.length};
    auto append = [&](Bytes bytes, std::string_view label) {
        auto offset = align_sector(patch.virtual_size);
        blocks(offset);
        auto end = align_sector(offset + bytes.size());
        narrow32(end);
        patch.spans.push_back({offset, std::move(bytes), false, std::string(label)});
        patch.virtual_size = end;
        return blocks(offset);
    };
    auto store = [&](const std::string& inner, Entry entry, Bytes bytes, std::string_view label) {
        entry.blocks = append(std::move(bytes), label);
        if (auto original_index = physical_toc.find(inner)) {
            auto physical_entry = entry;
            physical_entry.name = physical_toc.entries[*original_index].name;
            physical_toc.entries[*original_index] = physical_entry;
        }
        if (auto index = toc.find(inner))
            toc.entries[*index] = entry;
        else {
            for (auto slash = inner.find('/'); slash != std::string::npos; slash = inner.find('/', slash + 1)) {
                auto parent = std::string_view(inner).substr(0, slash);
                if (auto parent_index = toc.find(parent)) {
                    if (toc.entries[*parent_index].kind != EntryKind::directory)
                        throw std::runtime_error("package parent is not a directory: " + std::string(parent));
                } else {
                    Entry directory;
                    directory.kind = EntryKind::directory;
                    // The insertion grows the table by one; an empty child range ends there.
                    directory.first = narrow32(toc.entries.size() + 1);
                    insert_entry(toc, parent, directory);
                    trace.debug("PACKAGE DIRECTORY path={}/{}", path, parent);
                }
            }
            insert_entry(toc, inner, entry);
        }
    };
    std::set<std::string> children;
    for (const auto* mod : mods) {
        if (mod->archive_path == path && !mod->inner_path.empty()) {
            trace.debug("PACKAGE OVERRIDE path={} mod={} source={}", mod->relative_path, mod->mod_id,
                        trace_path(mod->disk_path));
            Entry old, candidate;
            auto index = toc.find(mod->inner_path);
            if (index) old = toc.entries[*index];
            try {
                auto bytes = prepare(*mod, old, candidate, crypto, enhanced, !index);
                store(mod->inner_path, candidate, std::move(bytes), mod->relative_path);
            } catch (const std::exception& e) { throw std::runtime_error(mod->relative_path + ": " + e.what()); }
        } else if (mod->archive_path.starts_with(path + "/")) {
            children.insert(archive_segments(mod->archive_path.substr(path.size() + 1)).front());
        }
    }
    // Whole replacements also replace cached TOCs of untouched descendants.
    if (replaced && enhanced) {
        auto paths = original.paths();
        for (std::size_t i = 1; i < paths.size(); ++i)
            if (original.entries[i].kind != EntryKind::directory && lower_ascii(paths[i]).ends_with(".rpf"))
                children.insert(lower_ascii(paths[i]));
    }
    for (const auto& inner : children) {
        auto child_path = path + "/" + inner;
        auto index = toc.find(inner);
        auto whole = whole_override(mods, child_path);
        if (!index && !whole) throw std::runtime_error("nested archive not found: " + child_path);
        std::optional<ArchiveFile> replacement;
        ArchiveView child = source;
        if (whole) {
            trace.debug("PACKAGE WHOLE path={} mod={} source={}", child_path, whole->mod_id,
                        trace_path(whole->disk_path));
            replacement.emplace(whole->disk_path);
            child = {&*replacement, 0, replacement->size()};
        } else
            child = child_view(source, toc.entries[*index]);
        std::optional<ArchiveView> old_child;
        if (stock_toc)
            if (auto old_index = stock_toc->find(inner)) old_child = child_view(*stock, stock_toc->entries[*old_index]);
        auto built = build_package_node(child, old_child, child_path, mods, crypto, enhanced, cache, cache_blocks,
                                        replaced || whole, trace, depth + 1);
        if (!whole && built.spans.empty()) continue;
        auto bytes = child.file->read(child.base, narrow32(child.length));
        bytes.resize(narrow32(built.virtual_size));
        overlay_read(built, 0, bytes, static_cast<std::size_t>(child.length));
        Entry candidate;
        if (index) candidate = toc.entries[*index];
        candidate.kind = EntryKind::binary;
        candidate.stored = 0;
        candidate.encrypted = 0;
        candidate.size = narrow32(bytes.size());
        try {
            store(inner, candidate, std::move(bytes), whole ? child_path : std::string{});
        } catch (const std::exception& e) { throw std::runtime_error(child_path + ": " + e.what()); }
        auto& aggregate = patch.spans.back();
        for (const auto& span : built.spans) {
            if (!span.source_path.empty())
                aggregate.sources.push_back({span.offset, span.bytes.size(), span.source_path});
            for (const auto& origin : span.sources)
                aggregate.sources.push_back({span.offset + origin.offset, origin.length, origin.path});
        }
    }
    std::optional<std::size_t> cache_header;
    if (enhanced && stock && (replaced || !patch.spans.empty()) && stock->length >= 80)
        cache_header = find_cached_toc(cache, stock->file->read(stock->base + 16, 64));
    auto cache_room = cache_header ? cached_toc_room(cache, *cache_header,
                                                     16 + stock_toc->entries.size() * 16 + stock_toc->names.size())
                                   : 0;
    if (!patch.spans.empty()) {
        toc.source_length = patch.virtual_size;
        auto encoded = encode_toc(toc, &crypto);
        auto room = align_sector(source.length);
        for (const auto& entry : original.entries)
            if (entry.kind != EntryKind::directory && entry.blocks) room = std::min(room, entry.offset());
        if (encoded.size() > room) {
            if (!cache_header || encoded.size() > cache_room)
                throw std::runtime_error(
                    "package additions exceed physical TOC room without sufficient cached TOC room");
            // Enhanced reads additions from cache; preserve physical indices and payload boundaries.
            physical_toc.source_length = patch.virtual_size;
            trace.debug("PACKAGE cached expansion path={} table_bytes={} physical_room={} cached_room={}", path,
                        encoded.size(), room, cache_room);
            encoded = encode_toc(physical_toc, &crypto);
        }
        patch.spans.push_back({0, std::move(encoded)});
    }
    if (enhanced && stock && (replaced || !patch.spans.empty())) {
        auto header = cache_header;
        trace.debug("PACKAGE CACHE path={} found={} header_offset={}", path, bool(header), header.value_or(0));
        if (header) {
            auto encoded = encode_toc(toc, &crypto);
            auto old_size = 16 + stock_toc->entries.size() * 16 + stock_toc->names.size();
            if (encoded.size() > cached_toc_room(cache, *header, old_size))
                throw std::runtime_error("package replacement exceeds cached TOC room: " + path);
            for (const auto& span : cache_blocks)
                if (span.offset == *header && span.bytes != encoded)
                    throw std::runtime_error("package archives have conflicting cached TOC signatures: " + path);
            cache_blocks.push_back({*header, std::move(encoded)});
        }
    }
    trace.debug("PACKAGE COMPOSED path={} spans={} virtual_bytes={}", path, patch.spans.size(), patch.virtual_size);
    return patch;
}
}  // namespace

ArchivePatch build_package_archive(const fs::path& root, const std::string& path,
                                   const std::vector<const Override*>& mods, const Crypto& crypto, bool enhanced,
                                   const Bytes& cache, std::vector<PatchSpan>& cache_blocks, const Trace& trace) {
    if (enhanced && cache.empty()) throw std::runtime_error("package archives require rpf.cache in Enhanced mode");
    std::optional<ArchiveFile> stock, replacement;
    std::optional<ArchiveView> old;
    if (fs::is_regular_file(root / fs::path(path))) {
        stock.emplace(root / fs::path(path));
        old = ArchiveView{&*stock, 0, stock->size()};
    }
    auto whole = whole_override(mods, path);
    if (whole) {
        trace.debug("PACKAGE WHOLE path={} mod={} source={}", path, whole->mod_id, trace_path(whole->disk_path));
        replacement.emplace(whole->disk_path);
    } else if (!stock)
        throw std::runtime_error("package base archive not found: " + path);
    auto& file = whole ? *replacement : *stock;
    return build_package_node({&file, 0, file.size()}, old, path, mods, crypto, enhanced, cache, cache_blocks,
                              whole != nullptr, trace);
}
}  // namespace sandloader::rpf_detail
