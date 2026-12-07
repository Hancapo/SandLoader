// RPF7 writer shared by loose DLC packs and rebuilt archives: layout planning, streamed output and build records.
#include "loose_dlc_internal.hpp"
#include <algorithm>
#include <atomic>
#include <fstream>

namespace sandloader::loose_dlc_detail {
namespace {
constexpr std::uint32_t rsc7_magic = 0x37435352;
std::atomic<unsigned> temporary_counter{0};
}  // namespace

// ---- archive layout ---------------------------------------------------------------------------------------------
Bytes prefix(const fs::path& path) {
    Handle file{CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (file.value == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot open " + trace_path(path));
    Bytes bytes(16);
    DWORD got = 0;
    if (!ReadFile(file.value, bytes.data(), 16, &got, nullptr) || got != 16)
        throw std::runtime_error("cannot read " + trace_path(path));
    return bytes;
}
namespace {
// Every RSC7 file becomes a resource entry; the known extensions must be RSC7 at this generation's version.
// converted: the member's converted bytes, which stand in for the file.
void file_entry(const Override& file, const VerifiedFile& input, const Bytes* converted, Entry& entry, bool enhanced) {
    auto extension = normalize(fs::path(file.relative_path).extension().string());
    const bool typed = extension == ".ytd" || extension == ".ydr" || extension == ".ydd" || extension == ".yft" ||
                       extension == ".ypt" || extension == ".ycd" || extension == ".ybn" || extension == ".ynv" ||
                       extension == ".ynd";
    const auto size = converted ? converted->size() : input.identity.size;
    Bytes header;
    if (converted && size >= 16)
        header.assign(converted->begin(), converted->begin() + 16);
    else if (size >= 16)
        header = prefix(file.disk_path);
    const bool rsc7 = header.size() == 16 && u32(header, 0) == rsc7_magic;
    if (typed && !rsc7) throw std::runtime_error(file.relative_path + ": resource requires an RSC7 header");
    if (!rsc7) {
        entry.kind = EntryKind::binary;
        entry.size = narrow32(size, file.relative_path);
        return;
    }
    if (auto version = resource_version(extension, enhanced); version && u32(header, 4) != version)
        throw std::runtime_error(
            std::format("{}: resource version {} needs conversion (this game expects {}), which is unavailable for it",
                        file.relative_path, u32(header, 4), version));
    if (size >= 0xffffff)
        throw std::runtime_error(file.relative_path + ": resource reaches the 16 MiB RPF7 size sentinel");
    entry.kind = EntryKind::resource;
    entry.stored = static_cast<std::uint32_t>(size);
    entry.system_flags = u32(header, 8);
    entry.graphics_flags = u32(header, 12);
}
}  // namespace
// Entries breadth-first with each directory's children sorted by (lowercase) name, file names first in the name
// table (16-bit offsets), payloads sector-aligned in entry order. Nested archives are planned the same way and
// their tables keyed by their own name and length, as the game reads them.
Plan plan(const Node& archive, const std::string& leaf, const Inputs& inputs, const Converted& converted,
          const Crypto& crypto, bool enhanced, std::size_t& archives) {
    Toc toc;
    toc.encryption = rpf_ng;
    toc.source_name = leaf;
    std::vector<const Node*> nodes{&archive};
    toc.entries.emplace_back().kind = EntryKind::directory;
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (i && nodes[i]->kind != Node::Kind::directory) continue;
        std::vector<const Node*> children;
        for (const auto& child : nodes[i]->children) children.push_back(&child);
        std::sort(children.begin(), children.end(), [](const Node* a, const Node* b) { return a->name < b->name; });
        toc.entries[i].first = static_cast<std::uint32_t>(toc.entries.size());
        toc.entries[i].count = static_cast<std::uint32_t>(children.size());
        for (const auto* child : children) {
            toc.entries.emplace_back().kind =
                child->kind == Node::Kind::directory ? EntryKind::directory : EntryKind::binary;
            nodes.push_back(child);
        }
        if (toc.entries.size() > 1000000) throw std::runtime_error(leaf + " has more than 1000000 entries");
    }
    toc.names = {0};
    std::map<std::string, std::uint32_t> names;
    for (bool directories : {false, true})
        for (std::size_t i = 1; i < toc.entries.size(); ++i) {
            if ((toc.entries[i].kind == EntryKind::directory) != directories) continue;
            auto [found, inserted] = names.try_emplace(nodes[i]->name, static_cast<std::uint32_t>(toc.names.size()));
            if (inserted) {
                toc.names.insert(toc.names.end(), nodes[i]->name.begin(), nodes[i]->name.end());
                toc.names.push_back(0);
            }
            if (!directories && found->second > UINT16_MAX)
                throw std::runtime_error(leaf + ": file names exceed the 64 KiB RPF7 name table");
            toc.entries[i].name = found->second;
        }
    toc.names.resize((toc.names.size() + 15) & ~std::size_t(15));
    Plan result;
    auto offset = align_sector(16 + toc.entries.size() * 16 + toc.names.size());
    for (std::size_t i = 1; i < toc.entries.size(); ++i) {
        auto& entry = toc.entries[i];
        if (entry.kind == EntryKind::directory) continue;
        const auto* node = nodes[i];
        Payload payload;
        if (node->kind == Node::Kind::archive) {
            result.children.push_back(plan(*node, node->name, inputs, converted, crypto, enhanced, archives));
            ++archives;
            payload.child = result.children.size() - 1;
            payload.length = result.children.back().length;
            entry.size = narrow32(payload.length, node->name);
        } else {
            auto replaced = converted.find(node->file);
            const Bytes* bytes = replaced == converted.end() ? nullptr : &replaced->second;
            payload.file = node->file;
            payload.converted = bytes;
            payload.length = bytes ? bytes->size() : inputs.at(node->file).identity.size;
            file_entry(*node->file, inputs.at(node->file), bytes, entry, enhanced);
        }
        if (!payload.length) continue;
        entry.blocks = sector(offset);
        payload.offset = offset;
        offset = align_sector(offset + payload.length);
        result.payloads.push_back(payload);
    }
    result.length = narrow32(offset, leaf);
    toc.source_length = result.length;
    result.header = encode_toc(toc, &crypto);
    return result;
}

// ---- output -----------------------------------------------------------------------------------------------------
Output::Output(const fs::path& path)
    : file_{CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr)} {
    if (file_.value == INVALID_HANDLE_VALUE)
        throw std::runtime_error(std::format("cannot create {} (error {})", trace_path(path), GetLastError()));
    buffer_.reserve(1 << 20);
}
void Output::write(std::span<const std::uint8_t> bytes) {
    while (!bytes.empty()) {
        auto room = std::min(bytes.size(), buffer_.capacity() - buffer_.size());
        buffer_.insert(buffer_.end(), bytes.begin(), bytes.begin() + room);
        bytes = bytes.subspan(room);
        if (buffer_.size() == buffer_.capacity()) flush();
    }
}
void Output::pad(std::uint64_t to) {
    static const Bytes zeros(4096, 0);
    while (position() < to)
        write(std::span(zeros).first(static_cast<std::size_t>(std::min<std::uint64_t>(zeros.size(), to - position()))));
}
void Output::copy(const Override& file, std::uint64_t length) {
    // Writers are denied while copying; the planned length must match exactly.
    Handle input{CreateFileW(file.disk_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr)};
    if (input.value == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot open " + trace_path(file.disk_path));
    Bytes chunk(1 << 20);
    std::uint64_t copied = 0;
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(input.value, chunk.data(), static_cast<DWORD>(chunk.size()), &got, nullptr))
            throw std::runtime_error("cannot read " + trace_path(file.disk_path));
        if (!got) break;
        copied += got;
        if (copied > length) break;
        write(std::span(chunk).first(got));
    }
    if (copied != length) throw std::runtime_error(file.relative_path + " changed while the pack was built");
}
// Rebuilt archives: a payload range of the mod's archive (or of the spill file). Handles stay open for the build.
void Output::copy_range(const fs::path& path, std::uint64_t offset, std::uint64_t length) {
    auto& input = inputs_[path.native()];
    if (!input) {
        input = std::make_unique<Handle>();
        input->value = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (input->value == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot open " + trace_path(path));
    }
    LARGE_INTEGER at{};
    at.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(input->value, at, nullptr, FILE_BEGIN))
        throw std::runtime_error("cannot seek in " + trace_path(path));
    chunk_.resize(1 << 20);
    while (length) {
        DWORD got = 0, want = static_cast<DWORD>(std::min<std::uint64_t>(chunk_.size(), length));
        if (!ReadFile(input->value, chunk_.data(), want, &got, nullptr) || got != want)
            throw std::runtime_error("cannot read " + trace_path(path) +
                                     " (it changed or was truncated while the archive was rebuilt)");
        write(std::span(chunk_).first(got));
        length -= got;
    }
}
std::string Output::finish() {
    flush();
    if (!FlushFileBuffers(file_.value)) throw std::runtime_error("cannot flush the generated archive");
    CloseHandle(file_.value);
    file_.value = INVALID_HANDLE_VALUE;
    return hash_.finish();
}
void Output::flush() {
    if (buffer_.empty()) return;
    DWORD wrote = 0;
    if (!WriteFile(file_.value, buffer_.data(), static_cast<DWORD>(buffer_.size()), &wrote, nullptr) ||
        wrote != buffer_.size())
        throw std::runtime_error(std::format("cannot write the generated archive (error {})", GetLastError()));
    hash_.add(buffer_);
    written_ += buffer_.size();
    buffer_.clear();
}
void emit(const Plan& plan, Output& out, std::uint64_t base) {
    out.write(plan.header);
    for (const auto& payload : plan.payloads) {
        out.pad(base + payload.offset);
        if (payload.converted)
            out.write(*payload.converted);
        else if (payload.range)
            out.copy_range(*payload.range, payload.range_offset, payload.length);
        else if (payload.file)
            out.copy(*payload.file, payload.length);
        else
            emit(plan.children[payload.child], out, base + payload.offset);
    }
    out.pad(base + plan.length);
}

// ---- reuse ------------------------------------------------------------------------------------------------------
void add_u64(Sha256& hash, std::uint64_t value) {
    std::uint8_t bytes[8];
    for (unsigned i = 0; i < 8; ++i) bytes[i] = static_cast<std::uint8_t>(value >> (8 * i));
    hash.add(bytes);
}
void add_text(Sha256& hash, std::string_view text) {
    add_u64(hash, text.size());
    hash.add({reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
}
std::string meta_text(const Meta& meta) {
    return std::format("SandLoader loose DLC archive\nformat={}\nkey={}\narchive={}\nbytes={}\nsha256={}\n",
                       loose_dlc_format, meta.key, meta.archive, meta.bytes, meta.sha256);
}
std::string rebuilt_meta_text(const Meta& meta) {
    return std::format("SandLoader rebuilt "
                       "archive\nformat={}\nkey={}\narchive={}\nbytes={}\nsha256={}\nconverted={}\nunconverted={}\n",
                       rebuilt_archive_format, meta.key, meta.archive, meta.bytes, meta.sha256, meta.converted,
                       meta.unconverted);
}
std::optional<Meta> read_meta(const fs::path& path, std::uint32_t expected) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return std::nullopt;
    Meta meta;
    std::string line;
    bool format = false;
    while (std::getline(input, line)) {
        auto equals = line.find('=');
        if (equals == std::string::npos) continue;
        auto key = line.substr(0, equals), value = line.substr(equals + 1);
        if (key == "format")
            format = value == std::to_string(expected);
        else if (key == "key")
            meta.key = value;
        else if (key == "archive")
            meta.archive = value;
        else if (key == "sha256")
            meta.sha256 = value;
        else if (key == "bytes" || key == "converted" || key == "unconverted")
            try {
                (key == "bytes"       ? meta.bytes
                 : key == "converted" ? meta.converted
                                      : meta.unconverted) = std::stoull(value);
            } catch (...) { return std::nullopt; }
    }
    return format ? std::optional<Meta>(std::move(meta)) : std::nullopt;
}
fs::path temporary(const fs::path& target) {
    auto path = target;
    path += std::format(L".{}-{}-{}.tmp", GetCurrentProcessId(), GetCurrentThreadId(), temporary_counter.fetch_add(1));
    return path;
}
void publish(const fs::path& temp, const fs::path& target) {
    if (!MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        auto error = GetLastError();
        std::error_code ignored;
        fs::remove(temp, ignored);
        throw std::runtime_error(
            std::format("cannot replace {} (error {}; is the game still running?)", trace_path(target), error));
    }
}
// The build record beside a generated archive, written last (temporary file + rename).
void record(const fs::path& folder, const std::string& text, std::string_view what) {
    std::error_code ignored;
    auto meta_temp = temporary(folder / meta_name);
    {
        std::ofstream output(meta_temp, std::ios::binary | std::ios::trunc);
        output.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!output.flush()) {
            output.close();
            fs::remove(meta_temp, ignored);
            throw std::runtime_error("cannot write the " + std::string(what) + " build record");
        }
    }
    publish(meta_temp, folder / meta_name);
}
}  // namespace sandloader::loose_dlc_detail
