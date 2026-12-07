#include "native_archive.hpp"
#include "sandloader/crypto.hpp"
#include "native_streaming.hpp"
#include "core/native_ui.hpp"
#include "sandloader/rpf.hpp"
#include <MinHook.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>

namespace sandloader {
namespace {
struct ArchiveRecord {
    std::uint64_t timestamp = 0, offset = 0;
    unsigned name = 0, mapped_name = 0;
    void* device = nullptr;
    unsigned physical_sector = 0, padding = 0;
    std::uint64_t handle = UINT64_MAX;
    void* raw_header = nullptr;
    void* collection = nullptr;
    std::uint16_t requests = 0;
    std::uint8_t initialized = 0, queued = 0, register_files = 0, cache_partition = 0, extra_data = 0,
                 contents_type = 0, flags = 0, flags2 = 0;
    std::array<std::uint8_t, 6> padding2{};
    std::uint64_t header_size = 0;
    unsigned streamer_handle = 0, last_use = 0;
    std::array<std::uint8_t, 8> tail{};
};
static_assert(sizeof(ArchiveRecord) == 104 && offsetof(ArchiveRecord, mapped_name) == 20 &&
              offsetof(ArchiveRecord, handle) == 40 && offsetof(ArchiveRecord, requests) == 64 &&
              offsetof(ArchiveRecord, header_size) == 80 && offsetof(ArchiveRecord, streamer_handle) == 88);
struct ArchiveSource {
    unsigned mapped_name, streamer_handle;
    std::uint64_t offset;
    bool operator==(const ArchiveSource&) const = default;
};
ArchiveSource source_of(const ArchiveRecord& record) {
    return {record.mapped_name, record.streamer_handle, record.offset};
}
struct ArchiveRecordView {
    ArchiveRecord* record;
    unsigned handle, flags;
    bool members_idle = true;
};
struct RegisteredArchiveFile {
    std::string name;
    unsigned entry;
};
void remember_archive_id(const std::string& name, unsigned index, std::map<std::string, unsigned>& ids,
                         std::map<unsigned, std::string>& names) {
    if (auto found = ids.find(name); found != ids.end() && found->second != index)
        throw std::runtime_error("archive registration changed the streaming ID for " + name);
    if (auto found = names.find(index); found != names.end() && found->second != name)
        throw std::runtime_error("archive filenames resolve to the same native streaming ID");
    ids.emplace(name, index);
    names.emplace(index, name);
}
void verify_archive_files(unsigned archive, std::span<const RegisteredArchiveFile> files,
                          std::map<std::string, unsigned>& ids, std::map<unsigned, std::string>& names, bool learn,
                          const std::function<StreamingFileBinding(std::string_view)>& lookup,
                          const std::function<StreamingState(unsigned)>& inspect) {
    std::vector<std::pair<std::string, unsigned>> found_ids;
    for (const auto& file : files) {
        auto found = lookup(file.name);
        if (!found.supported || found.index == UINT32_MAX)
            throw std::runtime_error("native archive did not register " + file.name);
        auto old = ids.find(file.name);
        if (old != ids.end() && old->second != found.index)
            throw std::runtime_error("native archive changed a retained file ID");
        if (inspect(found.index).handle != (archive << 16 | file.entry))
            throw std::runtime_error("native archive registered the wrong entry for " + file.name);
        found_ids.emplace_back(file.name, found.index);
    }
    for (const auto& [name, index] : ids)
        if (lookup(name).index != index) throw std::runtime_error("native archive freed a retained streaming slot");
    if (learn)
        for (const auto& [name, index] : found_ids) remember_archive_id(name, index, ids, names);
}
bool archive_closed(const ArchiveRecordView& view, unsigned archive) {
    const auto& record = *view.record;
    return view.handle == (0x80000000u | archive) && !(view.flags & 0xfbffff) && view.members_idle &&
           !record.requests && !record.initialized && !record.queued && !record.raw_header && !record.device &&
           record.handle == UINT64_MAX && !record.timestamp;
}
class ArchiveSwitch {
    std::function<void()> check_, close_;
    std::function<void(bool)> source_, open_;
    bool applied_ = false, dirty_ = false;

public:
    ArchiveSwitch(std::function<void()> check, std::function<void()> close, std::function<void(bool)> source,
                  std::function<void(bool)> open)
        : check_(std::move(check)), close_(std::move(close)), source_(std::move(source)), open_(std::move(open)) {}
    void set(bool next) {
        if (applied_ == next && !dirty_) return;
        check_();
        dirty_ = true;
        try {
            close_();
            source_(next);
            open_(next);
        } catch (...) {
            auto failure = std::current_exception();
            try {
                close_();
                source_(applied_);
                open_(applied_);
                dirty_ = false;
            } catch (const std::exception& recovery) {
                throw std::runtime_error(std::string("archive switch and recovery failed: ") + recovery.what());
            }
            std::rethrow_exception(failure);
        }
        applied_ = next;
        dirty_ = false;
    }
};
void validate_archive_close(const ArchiveRecordView& view, unsigned archive, std::span<ArchiveRecord* const> locked) {
    auto& record = *view.record;
    auto locks = unsigned(bool(record.flags & 2)) + unsigned((record.flags & 4) && !(record.flags & 8));
    if (view.handle != (0x80000000u | archive) || (view.flags & 3) > 1 || (view.flags & 0xfbfffc) ||
        !view.members_idle || record.queued || record.requests != locks || (record.flags & 0x10))
        throw std::runtime_error("archive requests or resources are not ready to close");
    if (bool(record.flags & 2) != (std::count(locked.begin(), locked.end(), view.record) == 1) ||
        std::count(locked.begin(), locked.end(), view.record) > 1)
        throw std::runtime_error("archive LRU membership is inconsistent");
}
void close_archive_record(const std::function<ArchiveRecordView()>& view, unsigned archive,
                          std::span<ArchiveRecord* const> locked, const std::function<void()>& close,
                          const std::function<void()>& shutdown) {
    auto before = view();
    validate_archive_close(before, archive, locked);
    auto& record = *before.record;
    {
        // CloseArchive otherwise drops an already-released user reference a second time.
        bool released_user = (record.flags & 12) == 12;
        if (released_user) record.flags &= ~4u;
        struct Restore {
            ArchiveRecord& record;
            bool user;
            ~Restore() {
                if (user) record.flags |= 4;
            }
        } restore{record, released_user};
        close();
    }
    auto after = view();
    if (after.record != before.record || after.handle != before.handle || (after.flags & 0xfbffff) || record.requests ||
        record.queued || record.initialized || record.raw_header || record.handle != UINT64_MAX)
        throw std::runtime_error("native archive close has not completed");
    // A failed LoadImageIfUnloaded may leave these fields even without a valid handle.
    if (record.device || record.timestamp) {
        shutdown();
        record.device = nullptr;
        record.timestamp = 0;
    }
    if (!archive_closed(view(), archive)) throw std::runtime_error("native archive is not closed");
}
class ArchiveSourceChange {
    ArchiveRecord* record_;
    unsigned archive_, name_;
    void* collection_;
    ArchiveSource before_, after_;
    std::function<ArchiveRecordView()> view_;
    bool applied_ = false;
    void set(const ArchiveSource& expected, const ArchiveSource& desired) {
        auto view = view_();
        if (view.record != record_ || record_->name != name_ || record_->collection != collection_ ||
            source_of(*record_) != expected)
            throw std::runtime_error("native archive source or identity changed");
        if (!archive_closed(view, archive_))
            throw std::runtime_error("native archive and its resources must be closed and idle before rebinding");
        record_->mapped_name = desired.mapped_name;
        record_->streamer_handle = desired.streamer_handle;
        record_->offset = desired.offset;
    }

public:
    ArchiveSourceChange(ArchiveRecord* record, unsigned archive, ArchiveSource source,
                        std::function<ArchiveRecordView()> view)
        : record_(record),
          archive_(archive),
          name_(record ? record->name : 0),
          collection_(record ? record->collection : nullptr),
          before_(record ? source_of(*record) : ArchiveSource{}),
          after_(source),
          view_(std::move(view)) {
        if (!record || !name_ || !collection_ || archive > UINT16_MAX || !view_ || !source.mapped_name ||
            source.streamer_handle == UINT32_MAX || !before_.mapped_name || before_.streamer_handle == UINT32_MAX)
            throw std::runtime_error("invalid native archive source binding");
    }
    void commit() {
        if (!applied_) {
            set(before_, after_);
            applied_ = true;
        }
    }
    void rollback() {
        if (applied_) {
            set(after_, before_);
            applied_ = false;
        }
    }
};
ArchiveRecord* archive_record(std::uint8_t* image, unsigned archive) {
    auto records = *reinterpret_cast<ArchiveRecord**>(image + 0x42f9bd0);
    auto count = *reinterpret_cast<std::uint16_t*>(image + 0x42f9bd8);
    auto capacity = *reinterpret_cast<std::uint16_t*>(image + 0x42f9bda);
    if (!records || count > capacity || archive >= count) throw std::runtime_error("native archive is not registered");
    return records + archive;
}
ArchiveRecordView archive_view(std::uint8_t* image, unsigned archive) {
    auto module = image + 0x42f9c20;
    if (*reinterpret_cast<std::uint8_t**>(module) != image + 0x262ddb0)
        throw std::runtime_error("unsupported native archive streaming module");
    auto first = *reinterpret_cast<unsigned*>(module + 8);
    auto entries = *reinterpret_cast<unsigned**>(image + 0x42f9e48);
    auto count = *reinterpret_cast<unsigned*>(image + 0x42f9e58);
    if (!entries || first > UINT32_MAX - archive || first + archive >= count)
        throw std::runtime_error("invalid native archive streaming index");
    return {archive_record(image, archive), std::atomic_ref(entries[2ull * (first + archive)]).load(),
            std::atomic_ref(entries[2ull * (first + archive) + 1]).load()};
}
std::string bounded_name(const char* name) {
    std::size_t length = 0;
    if (name)
        while (length < 256 && name[length]) ++length;
    if (!length || length == 256) throw std::runtime_error("invalid native archive source name");
    return {name, length};
}
ArchiveSource stage_source(std::uint8_t* image, const fs::path& snapshot, const Crypto& crypto) {
    if (!snapshot.is_absolute())
        throw std::runtime_error("native archive source must be an absolute immutable snapshot");
    auto name = trace_path(snapshot);
    if (name.empty() || name.size() >= 256 || name.find('\0') != std::string::npos)
        throw std::runtime_error("native archive source path exceeds native capacity");
    ArchiveFile file(snapshot);
    auto toc = read_toc(file, 0, &crypto);
    if (toc.encryption != rpf_ng || toc.entries.empty() || toc.entries.size() > 0x10000)
        throw std::runtime_error("native archive replacement requires an NG standalone RPF snapshot");
    auto hash = reinterpret_cast<unsigned (*)(unsigned, const char*)>(image + 0xaa4680)(1, name.c_str());
    auto lookup = reinterpret_cast<const char* (*)(unsigned, unsigned)>(image + 0xaa46c0);
    if (!hash) throw std::runtime_error("native archive source has a null path hash");
    if (auto old = lookup(1, hash); old && normalize_hook_path(bounded_name(old)) != normalize_hook_path(name))
        throw std::runtime_error("native archive source path hash collision");
    reinterpret_cast<void (*)(unsigned, unsigned, const char*)>(image + 0xaa4460)(1, hash, name.c_str());
    if (normalize_hook_path(bounded_name(lookup(1, hash))) != normalize_hook_path(name))
        throw std::runtime_error("native archive source name was not interned");
    auto device = reinterpret_cast<void* (*)(const char*, bool)>(image + 0x101810)(name.c_str(), true);
    if (!device) throw std::runtime_error("native archive source device is unavailable");
    auto vtable = *reinterpret_cast<std::uintptr_t**>(device);
    auto begin = reinterpret_cast<std::uintptr_t>(image), end = begin + 95703552;
    if (!vtable || vtable[2] < begin || vtable[2] >= end || vtable[13] < begin || vtable[13] >= end)
        throw std::runtime_error("unsupported native archive source device");
    std::uint64_t offset = 0;
    auto handle = reinterpret_cast<std::uint64_t (*)(void*, const char*, std::uint64_t*)>(vtable[2])(
        device, name.c_str(), &offset);
    if (handle == UINT64_MAX) throw std::runtime_error("native archive source could not open");
    reinterpret_cast<void (*)(void*, std::uint64_t)>(vtable[13])(device, handle);
    auto raw = reinterpret_cast<unsigned (*)(const char*, unsigned*, int)>(image + 0x1275a40)(name.c_str(), nullptr, 0);
    if (raw == UINT32_MAX) throw std::runtime_error("native raw streamer rejected the archive source");
    return {hash, raw, offset};
}
}  // namespace
namespace {
// Post-directory callback 0x50CB70 (archive interface vt[15]) re-reads localPack:/_manifest.ymf and
// appends it to the manifest manager without deduplication; its caller CE40E0 ignores the result.
using ManifestCallback = std::uintptr_t (*)(void*, unsigned);
ManifestCallback manifest_original = nullptr;
std::atomic<bool> manifest_armed = false;
thread_local int manifest_suppressed = -1;
std::uintptr_t manifest_hook(void* self, unsigned archive) {
    if (manifest_suppressed >= 0 && archive == static_cast<unsigned>(manifest_suppressed)) return 0;
    return manifest_original(self, archive);
}
struct ManifestScope {
    explicit ManifestScope(int archive) { manifest_suppressed = archive; }
    ~ManifestScope() { manifest_suppressed = -1; }
};
}  // namespace
bool arm_manifest_suppression(std::uint8_t* image) {
    static std::mutex mutex;
    std::lock_guard lock(mutex);
    if (manifest_armed) return true;
    constexpr const char* digest = "a3d99219ed200053a25f8ce67bb240f802d587cd0a3d97a8a44c3f22ccd8f111";
    if (!image || !native_ui::function_matches(image, 0x50cb70, 94, digest)) return false;
    auto interface = *reinterpret_cast<std::uint8_t**>(image + 0x42f9c98);
    auto vtable = interface ? *reinterpret_cast<void***>(interface) : nullptr;
    if (!vtable || vtable[15] != image + 0x50cb70) return false;
    Bytes original(94);
    std::memcpy(original.data(), image + 0x50cb70, original.size());
    auto mh = MH_Initialize();
    if (mh != MH_OK && mh != MH_ERROR_ALREADY_INITIALIZED) return false;
    if (MH_CreateHook(image + 0x50cb70, reinterpret_cast<void*>(&manifest_hook),
                      reinterpret_cast<void**>(&manifest_original)) != MH_OK)
        return false;
    if (MH_EnableHook(image + 0x50cb70) != MH_OK) {
        MH_RemoveHook(image + 0x50cb70);
        return false;
    }
    // Keeps function_matches (NativeArchiveChange guard, also used by clouds) accepting the hooked prologue.
    try {
        native_ui::remember_hook(image + 0x50cb70, original, digest, reinterpret_cast<void*>(&manifest_hook));
    } catch (...) {
        MH_DisableHook(image + 0x50cb70);
        MH_RemoveHook(image + 0x50cb70);
        return false;
    }
    manifest_armed = true;
    return true;
}
bool manifest_suppression_active() { return manifest_suppressed >= 0; }
struct NativeArchiveSource::Impl {
    std::uint8_t* image;
    std::uint16_t archive;
    NativeStreaming streaming;
    std::vector<unsigned> previous_members;
    ArchiveSourceChange change;
    Impl(std::uint8_t* base, std::uint16_t id, const fs::path& snapshot, const Crypto& crypto)
        : image(base),
          archive(id),
          streaming(base),
          previous_members(streaming.archive_entries(id)),
          change(archive_record(base, id), id, stage_source(base, snapshot, crypto), [this] { return view(); }) {}
    ArchiveRecordView view() {
        auto result = archive_view(image, archive);
        auto members = streaming.archive_entries(archive);
        members.insert(members.end(), previous_members.begin(), previous_members.end());
        std::sort(members.begin(), members.end());
        members.erase(std::unique(members.begin(), members.end()), members.end());
        for (auto index : members) result.members_idle = streaming.inspect(index).unloaded() && result.members_idle;
        return result;
    }
};
NativeArchiveSource::NativeArchiveSource(std::uint8_t* image, std::uint16_t archive, const fs::path& snapshot,
                                         const Crypto& crypto) {
    if (!image) throw std::runtime_error("archive binding requires a verified game image");
    struct Guard {
        std::size_t rva, size;
        const char* sha;
    };
    for (const auto& guard :
         std::array{Guard{0xaa4680, 25, "65839c70bb05a9b7d32f8d8d75d1947c65525bcf5adb069c8852f3dc1d6fe3ac"},
                    Guard{0xaa3e60, 15, "6d0106c719091cf1264ff6ff6dcd6e48230712bf2abecd6bb47cc309c099a59a"},
                    Guard{0x11a530, 139, "cf19c8d080a93fda1f03bb20d9dde3cd4a141c9c7493f86a0d46372cef16ca31"},
                    Guard{0xaa4460, 5, "ec7d2aa54ab353ae3e298f2752ca2bce4eae1ebdb8c1ddeefde03cd044576859"},
                    Guard{0xaa4470, 528, "4608bda0c0dfbe77b030047c63ef291a894b2afb2647247da5648bf2c458cdc5"},
                    Guard{0xaa46c0, 5, "ec7d2aa54ab353ae3e298f2752ca2bce4eae1ebdb8c1ddeefde03cd044576859"},
                    Guard{0xaa46d0, 613, "ec3e45886315180dd4a48f9b3d3a16583c1cebd19f7581fd245b7fa3a2d1b5c5"},
                    Guard{0x1275a40, 627, "e20f079eba922535c10c9cb9bcf9250e932c725aeb28a020d8e32bbedb140c00"},
                    Guard{0x101810, 5, "e0bf9b8846deff99cd3f2e917d82531729012e302dfa7483590df05974d84556"},
                    Guard{0xce24e0, 601, "a3eee34f180153c378f25aa46dc5abd53312d6c20e09cb05226653e7e9998ecc"}})
        if (!native_ui::function_matches(image, guard.rva, guard.size, guard.sha))
            throw std::runtime_error("unsupported native archive source function");
    if (*reinterpret_cast<std::uint8_t**>(image + 0x4151928) != image + 0xaa3e60)
        throw std::runtime_error("unsupported native archive path hash callback");
    impl_ = std::make_unique<Impl>(image, archive, snapshot, crypto);
}
NativeArchiveSource::~NativeArchiveSource() = default;
void NativeArchiveSource::commit() { impl_->change.commit(); }
void NativeArchiveSource::rollback() { impl_->change.rollback(); }

struct NativeArchiveChange::Impl {
    std::uint8_t* image;
    std::uint16_t archive;
    ArchiveRecord* record;
    unsigned logical_name;
    void* collection;
    ArchiveSource expected_source;
    NativeStreaming streaming;
    std::array<std::vector<RegisteredArchiveFile>, 2> files;
    std::map<std::string, unsigned> ids;
    std::map<unsigned, std::string> names;
    bool retain_manifest;
    NativeArchiveSource source;
    ArchiveSwitch switching;
    Impl(std::uint8_t* base, std::uint16_t id, const fs::path& current, const fs::path& next, const Crypto& crypto,
         bool manifest)
        : image(base),
          archive(id),
          record(archive_record(base, id)),
          logical_name(record->name),
          collection(record->collection),
          expected_source(source_of(*record)),
          streaming(base),
          retain_manifest(manifest),
          source(base, id, next, crypto),
          switching([this] { check(); }, [this] { close(); },
                    [this](bool next) {
                        if (next)
                            source.commit();
                        else
                            source.rollback();
                        expected_source = source_of(*record);
                    },
                    [this](bool next) { open(next); }) {
        files[0] = read_directory(current, true, crypto);
        files[1] = read_directory(next, false, crypto);
        verify(false, false);
    }
    std::vector<RegisteredArchiveFile> read_directory(const fs::path& path, bool current, const Crypto& crypto) {
        ArchiveFile input(path);
        auto toc = read_toc(input, 0, &crypto);
        if (toc.encryption != rpf_ng || toc.entries.size() > 0x10000)
            throw std::runtime_error("archive directory requires an NG standalone snapshot");
        auto paths = toc.paths();
        std::vector<RegisteredArchiveFile> result;
        for (unsigned i = 1; i < paths.size(); ++i)
            if (toc.entries[i].kind != EntryKind::directory) {
                auto name = normalize_hook_path(paths[i]);
                if (name.empty() || name.size() >= 256 || std::count(name.begin(), name.end(), '/') > 16)
                    throw std::runtime_error("archive filename cannot be represented by the native directory");
                auto manifest = name == "_manifest.ymf" || name.ends_with("/_manifest.ymf");
                if (manifest && retain_manifest) continue;
                if (manifest || name.ends_with(".rpf"))
                    throw std::runtime_error(
                        "live manifest and descendant archive registration still require their own transaction");
                auto binding = streaming.file(name);
                if (!binding.supported) continue;
                if (current && binding.index == UINT32_MAX)
                    throw std::runtime_error("current archive file has no native registration: " + name);
                if (binding.index != UINT32_MAX) {
                    auto state = streaming.inspect(binding.index);
                    if (state.handle && (state.handle >> 16) != archive)
                        throw std::runtime_error("archive file is owned by another native archive: " + name);
                    remember_archive_id(name, binding.index, ids, names);
                }
                result.push_back({std::move(name), i});
            }
        return result;
    }
    ArchiveRecordView view() {
        auto result = archive_view(image, archive);
        if (result.record != record || record->name != logical_name || record->collection != collection ||
            source_of(*record) != expected_source)
            throw std::runtime_error("archive identity changed during directory reload");
        if (!collection || *reinterpret_cast<std::uint8_t**>(collection) != image + 0x2488e90)
            throw std::runtime_error("unsupported native archive collection");
        auto members = streaming.archive_entries(archive);
        for (const auto& [index, name] : names) members.push_back(index);
        std::sort(members.begin(), members.end());
        members.erase(std::unique(members.begin(), members.end()), members.end());
        for (auto index : members) result.members_idle = streaming.inspect(index).unloaded() && result.members_idle;
        return result;
    }
    std::span<ArchiveRecord* const> locked() const {
        auto data = *reinterpret_cast<ArchiveRecord***>(image + 0x42f9be8);
        auto count = *reinterpret_cast<std::uint16_t*>(image + 0x42f9bf0);
        auto capacity = *reinterpret_cast<std::uint16_t*>(image + 0x42f9bf2);
        if (count > capacity || (count && !data)) throw std::runtime_error("invalid native archive LRU list");
        return {data, count};
    }
    void check() {
        if (*reinterpret_cast<void**>(image + 0x42f9c88)) throw std::runtime_error("native RPF cache reader is active");
        auto state = view();
        if (record->register_files != 1 || !(record->flags & 0x20) || (record->flags2 & 1))
            throw std::runtime_error("unsupported native archive registration mode");
        validate_archive_close(state, archive, locked());
    }
    void close() {
        check();
        reinterpret_cast<void (*)(void*, unsigned, bool)>(image + 0xce3bb0)(image + 0x42f9e48, archive, false);
        close_archive_record([this] { return view(); }, archive, locked(),
                             [this] { reinterpret_cast<void (*)(unsigned)>(image + 0xce24e0)(archive); },
                             [this] { reinterpret_cast<void (*)(void*)>(image + 0x10f6d0)(collection); });
    }
    void verify(bool next, bool learn) {
        verify_archive_files(
            archive, files[next], ids, names, learn, [this](std::string_view name) { return streaming.file(name); },
            [this](unsigned index) { return streaming.inspect(index); });
    }
    void open(bool next) {
        if (!archive_closed(view(), archive))
            throw std::runtime_error("archive must be closed before directory registration");
        if (retain_manifest && !manifest_armed)
            throw std::runtime_error("retained manifest requires the suppressed manifest callback");
        {
            ManifestScope scope(retain_manifest ? archive : -1);
            reinterpret_cast<void (*)(unsigned, bool)>(image + 0xce3860)(archive, false);
        }
        if (record->handle == UINT64_MAX || !record->initialized)
            throw std::runtime_error("native archive directory failed to open");
        verify(next, true);
        reinterpret_cast<void (*)(unsigned)>(image + 0xce2430)(archive);
        if (record->initialized || record->raw_header)
            throw std::runtime_error("native archive directory header did not retire");
    }
};
std::string NativeArchiveChange::unsupported(std::uint8_t* image, std::uint16_t archive) {
    if (!image) throw std::runtime_error("archive check requires a verified image");
    const auto& record = *archive_record(image, archive);
    if (record.register_files != 1 || !(record.flags & 0x20) || (record.flags2 & 1))
        return std::format("archive registration mode is not rebindable (files={} flags={:#x}/{:#x})",
                           record.register_files, record.flags, record.flags2);
    if (!record.collection || *reinterpret_cast<std::uint8_t**>(record.collection) != image + 0x2488e90)
        return "archive has no supported packfile";
    return {};
}
const void* NativeArchiveChange::packfile(std::uint8_t* image, std::uint16_t archive) {
    if (!image) throw std::runtime_error("archive check requires a verified image");
    return archive_record(image, archive)->collection;
}
NativeArchiveChange::NativeArchiveChange(std::uint8_t* image, std::uint16_t archive, const fs::path& current,
                                         const fs::path& next, const Crypto& crypto, bool retain_manifest) {
    if (!image) throw std::runtime_error("archive change requires a verified image");
    struct Guard {
        std::size_t rva, size;
        const char* sha;
    };
    for (const auto& guard :
         std::array{Guard{0xce3860, 160, "2add138c428cfe18c483f5600635fd5ec7a9ae71856cf62e07205ed5e09ca120"},
                    Guard{0xce2430, 156, "fe5e2ee62b01913e0afc9695ee21df03ccb2ce540e12926b66c6466bbe676fee"},
                    Guard{0xce40e0, 1507, "0592b4e016c52a9cce1c53cc0de554a17f65b0cca9110d5dcc0c3da81ab84daa"},
                    Guard{0xce3bb0, 483, "302a206d2a1422bd4d997a645ba91607ad12f5733e205f472dbfc094779b6f69"},
                    Guard{0x10f6d0, 173, "29dd6b648de6d7bdfcb11465212a84d3e70e30efe375f507cacc1fe8de962705"},
                    Guard{0x50cb70, 94, "a3d99219ed200053a25f8ce67bb240f802d587cd0a3d97a8a44c3f22ccd8f111"},
                    Guard{0xc5e020, 487, "52e2b72805710e5b06f156e134cc143ad17200c7667a1ffabfac5675d47eef7d"}})
        if (!native_ui::function_matches(image, guard.rva, guard.size, guard.sha))
            throw std::runtime_error("unsupported native archive directory function");
    auto interface = *reinterpret_cast<std::uint8_t**>(image + 0x42f9c98);
    auto vtable = interface ? *reinterpret_cast<void***>(interface) : nullptr;
    if (!vtable || vtable[15] != image + 0x50cb70)
        throw std::runtime_error("unsupported native post-directory callback");
    impl_ = std::make_unique<Impl>(image, archive, current, next, crypto, retain_manifest);
}
NativeArchiveChange::~NativeArchiveChange() = default;
void NativeArchiveChange::commit() { impl_->switching.set(true); }
void NativeArchiveChange::rollback() { impl_->switching.set(false); }
}  // namespace sandloader
