#include "live_files.hpp"
#include "core/native_ui.hpp"
#include "sandloader/rpf.hpp"
#include <windows.h>
#include <MinHook.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace sandloader::live_files {
namespace {
using GetDevice = void* (*)(const char*, bool);
using CacheLookup = void* (*)(void*, const char*);
struct RelativeDevice {
    void* vtable = nullptr;
    void* underlying = nullptr;
    std::array<char, 256> path{};
    std::int32_t offset = 0;
    bool read_only = true;
};
static_assert(sizeof(RelativeDevice) == 280 && offsetof(RelativeDevice, path) == 16 &&
              offsetof(RelativeDevice, offset) == 272 && offsetof(RelativeDevice, read_only) == 276);
}  // namespace
struct Routes {
    const void* owner = nullptr;
    std::unordered_map<std::string, RelativeDevice*> files;
};
namespace {
class Registry {
    void* vtable_;
    fs::path cache_;
    Trace trace_;
    const Crypto& crypto_;
    std::mutex mutex_;
    // Native streams/packfiles borrow device pointers beyond a route lookup.
    // Retain devices and immutable blobs for the process; repeated content is reused.
    std::unordered_map<std::string, std::unique_ptr<RelativeDevice>> devices_;
    fs::path blob(const Bytes& input, std::string_view logical_path) {
        if (input.size() > 128 * 1024 * 1024) throw std::runtime_error("live file exceeds snapshot limit");
        const bool archive = logical_path.ends_with(".rpf");
        const Bytes* data = &input;
        Bytes encoded;
        auto digest = native_ui::sha256(input);
        auto path = archive ? cache_ / digest / fs::path(logical_path).filename() : cache_ / (digest + ".bin");
        if (archive) {
            if (input.size() < 16) throw std::runtime_error("live archive header is truncated");
            std::array<std::uint32_t, 4> header;
            std::memcpy(header.data(), input.data(), 16);
            auto entries = std::uint64_t(header[1]) * 16;
            if (header[0] != rpf_magic || header[3] != rpf_open || !header[1] || header[1] > 0x10000 ||
                header[2] % 16 || 16 + entries + header[2] > input.size())
                throw std::runtime_error("live archive requires a bounded OPEN directory snapshot");
            encoded = input;
            // Initial open uses the physical name; streamed header reload uses the logical name.
            auto name = path.filename().string();
            crypto_.transform(std::span(encoded).subspan(16, static_cast<std::size_t>(entries)), rpf_ng, name,
                              encoded.size(), true);
            crypto_.transform(std::span(encoded).subspan(16 + static_cast<std::size_t>(entries), header[2]), rpf_ng,
                              name, encoded.size(), true);
            std::memcpy(encoded.data() + 12, &rpf_ng, 4);
            data = &encoded;
        }
        const auto& bytes = *data;
        fs::create_directories(path.parent_path());
        auto handle = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            if (GetLastError() != ERROR_FILE_EXISTS) throw std::runtime_error("cannot create live file snapshot");
        } else {
            DWORD written = 0;
            bool ok = bytes.empty() ||
                      (WriteFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
                       written == bytes.size());
            if (ok) ok = FlushFileBuffers(handle) != 0;
            CloseHandle(handle);
            if (!ok) {
                std::error_code error;
                fs::remove(path, error);
                throw std::runtime_error("cannot write live file snapshot");
            }
        }
        if (fs::file_size(path) != bytes.size() || read_loose(path) != bytes)
            throw std::runtime_error("live file snapshot content verification failed");
        return path;
    }

public:
    GetDevice original;
    std::atomic<Generation> active;
    Registry(void* vtable, fs::path cache, GetDevice resolver, const Crypto& crypto, Trace trace)
        : vtable_(vtable), cache_(fs::absolute(cache)), trace_(std::move(trace)), crypto_(crypto), original(resolver) {
        if (!resolver || !vtable) throw std::runtime_error("native live file resolver is unavailable");
        fs::create_directories(cache_);
    }
    Generation stage(std::span<const File> inputs) {
        std::lock_guard lock(mutex_);
        auto result = std::make_shared<Routes>();
        result->owner = this;
        for (const auto& file : inputs) {
            auto path = route_path(file.path);
            if (result->files.contains(path)) throw std::runtime_error("duplicate live file route: " + path);
            RelativeDevice* device = nullptr;
            if (file.bytes) {
                auto physical = trace_path(blob(*file.bytes, path));
                if (physical.size() >= 256)
                    throw std::runtime_error("live snapshot path exceeds native device capacity");
                auto key = path + '\n' + physical;
                auto found = devices_.find(key);
                if (found == devices_.end()) {
                    auto value = std::make_unique<RelativeDevice>();
                    value->vtable = vtable_;
                    value->underlying = original(physical.c_str(), true);
                    if (!value->underlying)
                        throw std::runtime_error("native resolver cannot open live snapshot device");
                    std::copy(physical.begin(), physical.end(), value->path.begin());
                    value->offset = static_cast<std::int32_t>(path.size());
                    found = devices_.emplace(std::move(key), std::move(value)).first;
                }
                device = found->second.get();
                trace_("LIVE FILE staged path={} bytes={} snapshot={}", path, file.bytes->size(), physical);
            } else
                trace_("LIVE FILE staged path={} state=absent", path);
            result->files.emplace(std::move(path), device);
        }
        return result;
    }
    fs::path snapshot(const Bytes& input, std::string_view logical_path) {
        if (!logical_path.ends_with(".rpf")) throw std::runtime_error("live archive snapshot requires an RPF path");
        std::lock_guard lock(mutex_);
        auto path = blob(input, logical_path);
        trace_("LIVE FILE archive snapshot path={} bytes={} snapshot={}", logical_path, input.size(), trace_path(path));
        return path;
    }
    bool owns(const void* device) {
        std::lock_guard lock(mutex_);
        return std::any_of(devices_.begin(), devices_.end(),
                           [&](const auto& item) { return item.second.get() == device; });
    }
};
std::atomic<Registry*> active_registry = nullptr;
GetDevice original_get_device = nullptr;
CacheLookup original_cache_lookup = nullptr;
std::mutex initialization_mutex;
void* get_device_hook(const char* path, bool read_only) noexcept {
    auto registry = active_registry.load(std::memory_order_acquire);
    if (!registry) return original_get_device ? original_get_device(path, read_only) : nullptr;
    if (read_only && path) try {
            auto routes = registry->active.load(std::memory_order_acquire);
            if (routes) {
                auto found = routes->files.find(normalize_hook_path(path));
                if (found != routes->files.end()) return found->second;
            }
        } catch (...) { return nullptr; }
    return registry->original(path, read_only);
}
void* cache_lookup_hook(void* device, const char* path) noexcept {
    // A newly routed archive must read its own TOC, including after rollback/remount.
    if (auto registry = active_registry.load(std::memory_order_acquire)) try {
            if (registry->owns(device)) return nullptr;
        } catch (...) { return nullptr; }
    return original_cache_lookup(device, path);
}
}  // namespace
void initialize(std::uint8_t* image, const fs::path& cache, const Crypto& crypto, const Trace& trace) {
    std::lock_guard lock(initialization_mutex);
    if (active_registry.load(std::memory_order_acquire)) return;
    if (!image) throw std::runtime_error("live file routing requires a verified game image");
    struct Guard {
        std::size_t rva, size;
        const char* sha;
    };
    for (const auto& guard :
         std::array{Guard{0x10caf0, 1731, "0a7790b84b3a4bfb0db33e27f2af688800953763d13381f2d114d64efbb2cee4"},
                    Guard{0x1100e0, 1158, "d16a936daa5c4422533ae782a241f0b0394713c2ccebe942bb57228b81f44f98"},
                    Guard{0x106710, 117, "5792fe206519084523c69df6fb166044f332c180b05fc7e9015afa4abf32af32"},
                    Guard{0x10a610, 117, "d3ba43c382dcbfbd906ec0abb0293cfb165ef54524f87fe44dc1ae7d2ce5bc6d"},
                    Guard{0x10a690, 127, "ec8b1fac6b162e1bfd64040d848ed6d0af9b4ccf609d55e4a42a6d8733ae8929"},
                    Guard{0x10aaf0, 110, "1aaebb07fc0784018ed621e494f50bee1f6a4ea13ba463ea9340e058098fcf68"},
                    Guard{0x10ab60, 110, "d28d955b6b327ecd9bc2547cd3479d77750763c64e6001d292a8b8969a096552"},
                    Guard{0x10ad30, 110, "b1506940c306f188d02af810673da2d8613ea4cf9d80281f0ccd1bd04a80205d"},
                    Guard{0x10ae90, 110, "634497d98e7084e3f9646f757232e9b66c7370cc594b6d8ba65809315794f4c8"}})
        if (!native_ui::function_matches(image, guard.rva, guard.size, guard.sha))
            throw std::runtime_error(std::format("unsupported live file function RVA {:x}", guard.rva));
    auto mh = MH_Initialize();
    if (mh != MH_OK && mh != MH_ERROR_ALREADY_INITIALIZED)
        throw std::runtime_error("live file hook initialization failed");
    auto target = image + 0x10caf0;
    auto cache_target = image + 0x1100e0;
    if (MH_CreateHook(target, reinterpret_cast<void*>(&get_device_hook),
                      reinterpret_cast<void**>(&original_get_device)) != MH_OK)
        throw std::runtime_error("live file device hook unavailable");
    try {
        if (MH_CreateHook(cache_target, reinterpret_cast<void*>(&cache_lookup_hook),
                          reinterpret_cast<void**>(&original_cache_lookup)) != MH_OK)
            throw std::runtime_error("live archive cache hook unavailable");
        auto registry = std::make_unique<Registry>(image + 0x2489490, cache, original_get_device, crypto, trace);
        if (MH_QueueEnableHook(target) != MH_OK || MH_QueueEnableHook(cache_target) != MH_OK ||
            MH_ApplyQueued() != MH_OK)
            throw std::runtime_error("live file hooks could not be enabled");
        // Borrowed native devices must survive until process termination.
        active_registry.store(registry.release(), std::memory_order_release);
        trace("LIVE FILE resolver and archive cache guard armed with no published routes");
    } catch (...) {
        MH_DisableHook(cache_target);
        MH_DisableHook(target);
        MH_RemoveHook(cache_target);
        MH_RemoveHook(target);
        original_get_device = nullptr;
        original_cache_lookup = nullptr;
        throw;
    }
}
Generation stage(std::span<const File> files) {
    auto registry = active_registry.load(std::memory_order_acquire);
    if (!registry) throw std::runtime_error("live file routing is not initialized");
    return registry->stage(files);
}
Generation publish(Generation routes) {
    auto registry = active_registry.load(std::memory_order_acquire);
    if (!registry || (routes && routes->owner != registry))
        throw std::runtime_error("live file generation belongs to another resolver");
    return registry->active.exchange(std::move(routes), std::memory_order_acq_rel);
}
fs::path snapshot_path(const Generation& routes, std::string_view path) {
    auto registry = active_registry.load(std::memory_order_acquire);
    if (!registry || !routes || routes->owner != registry)
        throw std::runtime_error("live file generation belongs to another resolver");
    auto found = routes->files.find(route_path(path));
    if (found == routes->files.end() || !found->second)
        throw std::runtime_error("live route has no immutable snapshot");
    auto physical = std::string_view(found->second->path.data());
    return fs::path(std::u8string(physical.begin(), physical.end()));
}
fs::path archive_snapshot(std::string_view logical_archive, const Bytes& bytes) {
    auto registry = active_registry.load(std::memory_order_acquire);
    if (!registry) throw std::runtime_error("live file routing is not initialized");
    return registry->snapshot(bytes, normalize_hook_path(logical_archive));
}
Generation current() {
    auto registry = active_registry.load(std::memory_order_acquire);
    return registry ? registry->active.load(std::memory_order_acquire) : nullptr;
}
}  // namespace sandloader::live_files
