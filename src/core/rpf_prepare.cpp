// Override payload preparation for the patch builders: Enhanced conversion, deflate/NG encryption, build cache.
#include "rpf_internal.hpp"
#include "sandloader/build_cache.hpp"
#include "sandloader/convert.hpp"
#include "sandloader/crypto.hpp"
#include <chrono>

namespace sandloader::rpf_detail {
// The persistent build cache and the converter of the build_patches call running on this thread, if any.
thread_local BuildCache* active_build_cache = nullptr;
thread_local Converter* active_converter = nullptr;

namespace {
std::string entry_extension(const Override& mod) { return normalize(fs::path(mod.inner_path).extension().string()); }

// converted: input came from the conversion bridge (or is a YCD it verified), so it must have the converted version.
// why: the reason a Legacy resource stayed unconverted, for the rejection message.
Bytes prepare_input(const Override& mod, Bytes input, const Entry& original, Entry& candidate, const Crypto& crypto,
                    bool enhanced, bool adding, bool converted = false, std::string_view why = {}) {
    candidate = original;
    auto extension = entry_extension(mod);
    auto metadata = extension == ".ymap" || extension == ".ytyp";
    auto metadata_resource = metadata && input.size() >= 4 && u32(input, 0) == 0x37435352;
    if (original.kind == EntryKind::resource || metadata_resource ||
        (adding && (extension == ".ytd" || extension == ".ydr" || extension == ".ydd" || extension == ".yft" ||
                    extension == ".ypt" || extension == ".ycd" || extension == ".ybn" || extension == ".ynv" ||
                    extension == ".ynd"))) {
        if (input.size() < 16 || u32(input, 0) != 0x37435352)
            throw std::runtime_error("resource replacement requires RSC7 header");
        auto version = converted ? converted_version(extension, enhanced) : resource_version(extension, enhanced);
        if (!version || u32(input, 4) != version) {
            if (why.empty())
                why = enhanced ? "not a Legacy version SandLoader converts" : "Legacy builds do not convert resources";
            throw std::runtime_error(
                std::format("resource needs conversion (version {}, this game expects {}), which is unavailable: {}",
                            u32(input, 4), version ? std::to_string(version) : std::string("a converted file"), why));
        }
        if (input.size() >= 0xffffff)
            throw std::runtime_error("replacement resource reaches the reserved size sentinel");
        candidate.kind = EntryKind::resource;
        candidate.stored = static_cast<std::uint32_t>(input.size());
        candidate.system_flags = u32(input, 8);
        candidate.graphics_flags = u32(input, 12);
        candidate.size = 0;
        candidate.encrypted = 0;
        return input;
    }
    candidate.size = narrow32(input.size());
    if (adding) {
        candidate.stored = 0;
        candidate.encrypted = 0;
        return input;
    }
    // The stored length is 24 bits; a larger file is kept uncompressed (stored 0), as the game ships its shader banks.
    // Only inputs above the field qualify, so a cached payload above it is unambiguously uncompressed. A stock entry
    // that is itself uncompressed skips deflate: Zopfli on a 150 MB bank runs for hours.
    auto uncompressed = [&] {
        candidate.stored = 0;
        candidate.encrypted = 0;
        return std::move(input);
    };
    if (input.size() > 0xffffff && original.stored == 0) return uncompressed();
    auto bytes = deflate_raw(input);
    if (bytes.size() <= original.stored) bytes.resize(original.stored);
    if (bytes.size() > 0xffffff) {
        if (input.size() <= 0xffffff) throw std::runtime_error("compressed payload exceeds 24-bit length");
        return uncompressed();
    }
    candidate.stored = static_cast<std::uint32_t>(bytes.size());
    if (original.encrypted == 1)
        crypto.transform(bytes, rpf_ng, fs::path(mod.inner_path).filename().string(), candidate.size, true);
    return bytes;
}

// Enhanced builds convert Legacy-generation mod resources before preparing them (convert.hpp), wherever the version
// check below applies: replaced resource entries, resource additions and RSC7 YMAP/YTYP (whatever the stock entry kind),
// at any nesting depth. nullopt keeps the file itself; why then says why a Legacy resource stayed unconverted. A
// usable_unconverted file passes the version check by itself, so its failed conversion is rejected here, except a
// kept_on_failure YMAP/YTYP, which is used unconverted as before conversion covered it.
std::optional<Bytes> converted_input(const Override& mod, const Entry& original, bool enhanced, bool adding,
                                     std::string& why) {
    auto* converter = active_converter;
    auto extension = entry_extension(mod);
    auto metadata = extension == ".ymap" || extension == ".ytyp";
    // Generated records are loader-made XML, never resources.
    if (!converter || !enhanced || mod.generated || !convert_kind(extension) ||
        (original.kind != EntryKind::resource && !adding && !metadata))
        return std::nullopt;
    Bytes header;
    {
        ArchiveFile file(mod.disk_path);
        if (file.size() < 16) return std::nullopt;
        header = file.read(0, 16);
    }
    if (!conversion_candidate(extension, header, enhanced)) return std::nullopt;
    auto result = converter->convert(mod.disk_path, mod.relative_path, extension, enhanced);
    if (result.status == Converter::Status::converted) return std::move(result.bytes);
    if (result.status == Converter::Status::unchanged) return read_loose(mod.disk_path);
    if (result.status == Converter::Status::failed && kept_on_failure(extension)) return read_loose(mod.disk_path);
    if (result.status == Converter::Status::failed && usable_unconverted(extension))
        throw std::runtime_error("Legacy resource could not be converted for Enhanced: " + result.message);
    why = std::move(result.message);
    return std::nullopt;
}
}  // namespace

// Replaced binary entries are deflated (and NG-encrypted) on every build; the persistent cache keeps those bytes.
// Resources, additions, generated input and metadata extensions (whose kind depends on content) bypass it.
Bytes prepare(const Override& mod, const Entry& original, Entry& candidate, const Crypto& crypto, bool enhanced,
              bool adding) {
    if (original.kind == EntryKind::directory) throw std::runtime_error("cannot replace a directory");
    std::string why;
    if (auto converted = converted_input(mod, original, enhanced, adding, why))
        return prepare_input(mod, std::move(*converted), original, candidate, crypto, enhanced, adding, true);
    auto* cache = active_build_cache;
    auto extension = entry_extension(mod);
    if (!cache || mod.generated || adding || original.kind != EntryKind::binary || extension == ".ymap" ||
        extension == ".ytyp")
        return prepare_input(mod, mod.generated ? *mod.generated : read_loose(mod.disk_path), original, candidate,
                             crypto, enhanced, adding, false, why);
    EntryKeyInputs key_inputs;
    key_inputs.original = original;
    key_inputs.enhanced = enhanced;
    if (original.encrypted == 1) {
        key_inputs.ng_name = fs::path(mod.inner_path).filename().string();
        key_inputs.crypto_identity = cache->crypto_identity(crypto);
    }
    std::string key;
    if (auto content = cache->content(mod.disk_path); content && content->identity.size <= UINT32_MAX) {
        key_inputs.content_digest = content->digest;
        key_inputs.content_size = content->identity.size;
        key = entry_cache_key(key_inputs);
        if (auto hit = cache->lookup(key)) {
            candidate = original;
            candidate.size = static_cast<std::uint32_t>(key_inputs.content_size);
            // Payloads above the 24-bit stored length are only ever kept uncompressed (prepare_input).
            candidate.stored = hit->size() > 0xffffff ? 0 : narrow32(hit->size());
            if (!candidate.stored) candidate.encrypted = 0;
            return std::move(*hit);
        }
    }
    auto started = std::chrono::steady_clock::now();
    auto input = read_loose(mod.disk_path);
    // Key on what was actually read, so a file changed after its identity check never stores stale bytes.
    auto digest = sha256(input);
    if (digest != key_inputs.content_digest || input.size() != key_inputs.content_size) {
        if (!key.empty()) cache->forget(mod.disk_path);
        key_inputs.content_digest = std::move(digest);
        key_inputs.content_size = input.size();
        key = entry_cache_key(key_inputs);
    }
    auto bytes = prepare_input(mod, std::move(input), original, candidate, crypto, enhanced, adding);
    cache->store(key, bytes,
                 std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started));
    return bytes;
}

void insert_entry(Toc& toc, std::string_view path, Entry candidate) {
    auto slash = path.rfind('/');
    auto parent_path = slash == std::string_view::npos ? std::string_view{} : path.substr(0, slash);
    auto leaf = path.substr(slash == std::string_view::npos ? 0 : slash + 1);
    auto parent_index = toc.find(parent_path);
    if (!parent_index || toc.entries[*parent_index].kind != EntryKind::directory)
        throw std::runtime_error("addition parent directory not found");
    candidate.name = narrow32(toc.names.size());
    if (candidate.name > UINT16_MAX) throw std::runtime_error("addition name table exceeds 16-bit file name offsets");
    const auto parent = toc.entries[*parent_index];
    auto position = std::size_t(parent.first), end = position + parent.count;
    while (position < end && lower_ascii(toc.name(position)) <= leaf) ++position;
    for (std::size_t i = 0; i < toc.entries.size(); ++i) {
        auto& dir = toc.entries[i];
        if (dir.kind != EntryKind::directory) continue;
        if (i == *parent_index)
            ++dir.count;
        else if (dir.first >= position)
            ++dir.first;
    }
    toc.entries.insert(toc.entries.begin() + position, candidate);
    toc.names.insert(toc.names.end(), leaf.begin(), leaf.end());
    toc.names.push_back(0);
}
}  // namespace sandloader::rpf_detail
