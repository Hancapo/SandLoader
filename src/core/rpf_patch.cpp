// Override-mode archive patching: in-place and appended payload spans, Legacy nested rebuilds, TOC and cache edits.
#include "rpf_internal.hpp"
#include "sandloader/cache.hpp"
#include "sandloader/crypto.hpp"
#include <algorithm>
#include <map>
#include <set>
#include <unordered_map>

namespace sandloader::rpf_detail {
namespace {
struct WorkState {
    Toc original;
    std::uint64_t parent_base = 0;
    std::size_t parent_index = 0;
    std::unordered_map<std::uint32_t, Entry> edits;
    // Original 32-bit keys and MSVC iteration order govern overlapping payload spans.
    std::unordered_map<std::uint32_t, Bytes> deferred;
    std::set<std::size_t> grown;
    std::vector<const Override*> additions;
    bool rebuild = false, rebuilt = false;
};

Toc edited(const WorkState& state) {
    auto toc = state.original;
    for (const auto& [index, entry] : state.edits) toc.entries.at(index) = entry;
    return toc;
}

Bytes rebuild_nested(ArchiveFile& file, const WorkState& state, std::uint64_t base, const Crypto& crypto) {
    auto toc = edited(state);
    std::vector<std::size_t> indices;
    for (std::size_t i = 0; i < toc.entries.size(); ++i)
        if (toc.entries[i].kind != EntryKind::directory) indices.push_back(i);
    std::sort(indices.begin(), indices.end(),
              [&](auto a, auto b) { return state.original.entries[a].blocks < state.original.entries[b].blocks; });
    Bytes blob(static_cast<std::size_t>(align_sector(16 + toc.entries.size() * 16 + toc.names.size())));
    for (auto index : indices) {
        const auto& original = state.original.entries[index];
        auto deferred = state.deferred.find(narrow32(index));
        // Descendant work states are deliberately not applied to this opaque copy.
        Bytes payload;
        if (deferred != state.deferred.end())
            payload = deferred->second;
        else {
            auto length = original.length();
            if (original.kind == EntryKind::resource && original.stored == 0xffffff) {
                auto prefix = file.read(base + original.offset(), 16);
                length = stored_length(original, prefix);
            }
            if (length) payload = file.read(base + original.offset(), static_cast<std::size_t>(length));
        }
        toc.entries[index].blocks = payload.empty() ? 0 : blocks(blob.size());
        narrow32(align_sector(blob.size() + payload.size()));
        blob.insert(blob.end(), payload.begin(), payload.end());
        blob.resize(static_cast<std::size_t>(align_sector(blob.size())));
    }
    toc.source_length = blob.size();
    // A full rebuild attempts both AES calls without checking their results.
    auto prefix = encode_toc_impl(toc, &crypto, true);
    std::copy(prefix.begin(), prefix.end(), blob.begin());
    return blob;
}
}  // namespace

ArchivePatch build_archive(const fs::path& root, const std::string& path, const std::vector<const Override*>& mods,
                           std::vector<std::string>& diagnostics, const Crypto& crypto, bool enhanced,
                           const Bytes& original_cache, std::vector<PatchSpan>& cache_blocks,
                           std::vector<PatchSpan>& cache_entries, const Trace& trace, const Trace& progress,
                           std::size_t& processed, std::size_t total) {
    trace.debug("ARCHIVE begin path={} overrides={}", path, mods.size());
    ArchiveFile file(root / fs::path(path));
    const auto original_end = align_sector(file.size());
    ArchivePatch patch{path, {}, file.size(), original_end};
    std::map<std::uint64_t, WorkState> states;
    states[0].original = read_toc(file, 0, &crypto);
    trace.debug("ARCHIVE opened path={} physical_bytes={} entries={} encryption=0x{:08x}", path, file.size(),
                states[0].original.entries.size(), states[0].original.encryption);
    auto append = [&](Bytes bytes, std::string_view source = {}) {
        auto offset = align_sector(patch.virtual_size);
        blocks(offset);
        if (bytes.size() > UINT64_MAX - offset) throw std::overflow_error("virtual EOF overflow");
        auto end = align_sector(offset + bytes.size());
        patch.spans.push_back({offset, std::move(bytes), false, std::string(source)});
        patch.virtual_size = end;
        return offset;
    };
    for (const auto* mod : mods) {
        progress("Patching {}/{}: {}", ++processed, total, mod->relative_path);
        try {
            trace.debug("OVERRIDE begin path={} source={} generated={}", mod->relative_path, trace_path(mod->disk_path),
                        bool(mod->generated));
            auto toc = states.at(0).original;
            std::uint64_t base = 0, parent_base = 0;
            std::size_t parent_index = 0;
            auto chain = archive_segments(mod->archive_path);
            for (std::size_t i = 1; i < chain.size(); ++i) {
                auto index = toc.find(chain[i]);
                if (!index) throw std::runtime_error("nested archive not found: " + chain[i]);
                const auto entry = toc.entries[*index];
                if (entry.kind != EntryKind::binary) throw std::runtime_error("nested archive is not binary");
                parent_base = base;
                parent_index = *index;
                auto name = toc.name(*index);
                base += entry.offset();
                toc = read_toc(file, base, &crypto, name, entry.length());
                trace.debug("NESTED archive={} child={} base={} declared_bytes={} encryption=0x{:08x}", path, name,
                            base, entry.length(), toc.encryption);
                if (entry.stored) throw std::runtime_error("nested archive is compressed");
            }
            auto [it, inserted] = states.try_emplace(base);
            auto& state = it->second;
            if (inserted) {
                state.original = std::move(toc);
                state.parent_base = parent_base;
                state.parent_index = parent_index;
            }
            // Aliased offsets share rebuild state, but each traversal supplies its own decoded lookup TOC.
            const auto& current = inserted ? state.original : toc;
            auto index = current.find(mod->inner_path);
            if (!index) {
                if (base && !enhanced) throw std::runtime_error("nested additions are unsupported in Legacy archives");
                auto slash = mod->inner_path.rfind('/');
                auto parent = slash == std::string::npos ? "" : mod->inner_path.substr(0, slash);
                auto parent_entry = current.find(parent);
                if (!parent_entry || current.entries[*parent_entry].kind != EntryKind::directory)
                    throw std::runtime_error("addition parent directory not found");
                state.additions.push_back(mod);
                trace.debug("OVERRIDE queued addition path={} base={}", mod->relative_path, base);
                continue;
            }
            const auto& original = current.entries[*index];
            Entry candidate;
            auto bytes = prepare(*mod, original, candidate, crypto, enhanced);
            trace.debug("OVERRIDE prepared path={} entry={} old_offset={} old_bytes={} payload_bytes={} "
                        "logical_bytes={} encrypted={}",
                        mod->relative_path, *index, base + original.offset(), original.length(), bytes.size(),
                        candidate.size, candidate.encrypted);
            if (base && !enhanced) {
                if (bytes.size() > original.length()) {
                    if (parent_base)
                        throw std::runtime_error("Legacy growth deeper than one nested RPF is unsupported");
                    state.rebuild = true;
                    state.grown.insert(*index);
                }
                trace.debug("OVERRIDE deferred path={} rebuild={} replaces_prior={}", mod->relative_path, state.rebuild,
                            state.deferred.contains(narrow32(*index)));
                state.deferred[narrow32(*index)] = std::move(bytes);
            } else {
                auto offset = base + original.offset();
                auto capacity =
                    original.kind == EntryKind::resource ? original.length() : align_sector(original.length());
                if (bytes.size() > capacity) {
                    candidate.blocks = blocks(align_sector(patch.virtual_size) - base);
                    trace.debug("OVERRIDE relocated path={} offset={} bytes={}", mod->relative_path,
                                base + candidate.offset(), bytes.size());
                    append(std::move(bytes), mod->relative_path);
                } else {
                    if (offset > file.size() || bytes.size() > file.size() - offset)
                        throw std::runtime_error("in-place payload outside file");
                    trace.debug("OVERRIDE in-place path={} offset={} bytes={}", mod->relative_path, offset,
                                bytes.size());
                    patch.spans.push_back({offset, std::move(bytes), false, mod->relative_path});
                }
            }
            // Compare against the original, so a later equal candidate does not erase an older edit.
            trace.debug("OVERRIDE metadata path={} changed={} prior_edit={}", mod->relative_path,
                        !(candidate == original), state.edits.contains(narrow32(*index)));
            if (!(candidate == original)) state.edits[narrow32(*index)] = candidate;
        } catch (const std::exception& e) {
            trace("WARN OVERRIDE rejected path={}: {}", mod->relative_path, e.what());
            diagnostics.push_back(mod->relative_path + ": " + e.what());
        }
    }

    for (auto& [base, state] : states) {
        if (!base || !state.rebuild) continue;
        progress("Rebuilding nested archive: {}", path);
        try {
            if (state.parent_base) throw std::runtime_error("cannot relocate a deep nested archive");
            auto blob = rebuild_nested(file, state, base, crypto);
            trace.debug("REBUILD archive={} old_base={} new_base={} bytes={} descendant_spans=original_offsets", path,
                        base, align_sector(patch.virtual_size), blob.size());
            auto parent = states.at(0).original.entries.at(state.parent_index);
            parent.stored = 0;
            parent.size = narrow32(blob.size());
            parent.blocks = blocks(align_sector(patch.virtual_size));
            append(std::move(blob));
            states.at(0).edits[narrow32(state.parent_index)] = parent;
            state.rebuilt = true;
        } catch (const std::exception& e) {
            trace("WARN REBUILD archive={} base={} rolled_back_grown_entries={}: {}", path, base, state.grown.size(),
                  e.what());
            diagnostics.push_back(path + " nested rebuild: " + e.what());
            for (auto index : state.grown) {
                state.edits.erase(narrow32(index));
                state.deferred.erase(narrow32(index));
            }
        }
    }

    for (auto& [base, state] : states) {
        if (state.rebuilt) continue;
        for (const auto& [index, bytes] : state.deferred) {
            auto offset = base + state.original.entries[index].offset();
            if (offset > file.size() || bytes.size() > file.size() - offset) {
                state.edits.erase(index);
                diagnostics.push_back(path + ": deferred payload outside file");
                continue;
            }
            patch.spans.push_back({offset, bytes});
        }
        auto toc = edited(state);
        std::optional<std::size_t> cache_header;
        if (enhanced && !original_cache.empty()) {
            try {
                cache_header = find_cached_toc(original_cache, file.read(base + 16, 64));
            } catch (const std::runtime_error&) { /* A failed signature read is a cache miss. */
            }
        }
        if (enhanced)
            trace.debug("CACHE lookup archive={} base={} found={} header_offset={}", path, base, bool(cache_header),
                        cache_header.value_or(0));
        if (enhanced && !cache_header && !state.additions.empty()) {
            diagnostics.push_back(path + ": cached TOC missing; additions skipped");
            state.additions.clear();
        }
        bool added = false;
        for (const auto* mod : state.additions) {
            progress("Adding: {}", mod->relative_path);
            try {
                auto slash = mod->inner_path.rfind('/');
                auto parent_path = slash == std::string::npos ? "" : mod->inner_path.substr(0, slash);
                auto found_parent = toc.find(parent_path);
                if (!found_parent || toc.entries[*found_parent].kind != EntryKind::directory)
                    throw std::runtime_error("addition parent directory no longer found");
                Entry candidate, empty;
                auto bytes = prepare(*mod, empty, candidate, crypto, enhanced, true);
                candidate.blocks = blocks(align_sector(patch.virtual_size) - base);
                candidate.name = narrow32(toc.names.size());
                if (candidate.name > UINT16_MAX)
                    throw std::runtime_error("addition name table exceeds 16-bit file name offsets");
                append(std::move(bytes), mod->relative_path);
                trace.debug("ADDITION appended path={} base={} offset={} bytes={} kind={}", mod->relative_path, base,
                            base + candidate.offset(), candidate.length(),
                            candidate.kind == EntryKind::resource ? "resource" : "raw binary");
                insert_entry(toc, mod->inner_path, candidate);
                added = true;
            } catch (const std::exception& e) {
                trace("WARN ADDITION rejected path={}: {}", mod->relative_path, e.what());
                diagnostics.push_back(mod->relative_path + ": " + e.what());
            }
        }
        if (state.edits.empty() && !added) continue;
        if (!base && !enhanced && patch.virtual_size > original_end) toc.source_length = patch.virtual_size;
        Bytes bytes;
        if (added) {
            bytes = encode_toc_impl(toc, &crypto, true);
            std::uint64_t first_data = 0;
            for (const auto& entry : state.original.entries)
                if (entry.kind != EntryKind::directory && entry.blocks && (!first_data || entry.offset() < first_data))
                    first_data = entry.offset();
            if (enhanced && cache_header)
                first_data = cached_toc_room(original_cache, *cache_header,
                                             16 + state.original.entries.size() * 16 + state.original.names.size());
            if (bytes.size() > first_data) {
                trace("WARN TOC archive={} base={} needed={} available={} retaining_orphan_payloads=true", path, base,
                      bytes.size(), first_data);
                diagnostics.push_back(
                    path + ": additions exceed TOC room; retaining appended payload spans and existing edits");
                added = false;
            }
        }
        if (!enhanced && added)
            patch.spans.push_back({base, std::move(bytes)});
        else if (!enhanced && !base && toc.encryption == rpf_ng && patch.virtual_size > original_end) {
            auto fallback = edited(state);
            fallback.source_length = patch.virtual_size;
            bytes = encode_toc(fallback, &crypto);
            bytes.erase(bytes.begin(), bytes.begin() + 16);
            patch.spans.push_back({16, std::move(bytes)});
        } else if (added && cache_header) {
            cache_blocks.push_back({*cache_header, std::move(bytes)});
        } else {
            if (enhanced && !cache_header && !state.edits.empty())
                diagnostics.push_back(path + ": cached TOC missing; physical entry edits only");
            for (const auto& [index, entry] : state.edits) {
                auto start = 16 + index * 16;
                Bytes encoded(16);
                try {
                    encode_entry(entry, encoded, 0);
                    crypto.transform(encoded, toc.encryption, toc.source_name, toc.source_length, true);
                } catch (const std::runtime_error& e) {
                    diagnostics.push_back(path + " TOC entry " + std::to_string(index) + ": " + e.what());
                    continue;
                }
                patch.spans.push_back({base + start, encoded});
                if (cache_header) cache_entries.push_back({*cache_header + start, std::move(encoded)});
            }
        }
    }
    if (enhanced || patch.virtual_size == original_end) {
        patch.original_size = 0;
        patch.virtual_size = 0;
    }
    trace.debug("ARCHIVE done path={} spans={} virtual_size={}", path, patch.spans.size(), patch.virtual_size);
    for (const auto& span : patch.spans)
        trace.debug("SPAN archive={} offset={} bytes={} full_read={}", path, span.offset, span.bytes.size(),
                    span.require_full_read);
    return patch;
}
}  // namespace sandloader::rpf_detail
