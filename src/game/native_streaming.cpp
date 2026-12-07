#include "native_streaming.hpp"
#include "core/native_ui.hpp"
#include <atomic>
#include <array>
#include <cstring>
#include <stdexcept>
#include <unordered_set>

namespace sandloader {
namespace {
struct StreamEntry {
    std::uint32_t handle, flags;
};
struct ModuleRange {
    std::uint8_t* module;
    std::uint32_t end, padding;
};
static_assert(sizeof(StreamEntry) == 8 && sizeof(ModuleRange) == 16);
using Remove = void (*)(void*, unsigned);
using References = int (*)(void*, unsigned);
using Object = void* (*)(void*, unsigned);
StreamingFileBinding find_streaming_file(std::string_view input, unsigned total, std::uintptr_t image_begin,
                                         std::uintptr_t image_end,
                                         const std::function<std::uint8_t*(const char*)>& module_for) {
    if (input.empty() || input.size() >= 256 || input.find('\0') != std::string_view::npos)
        throw std::runtime_error("invalid native streaming filename");
    auto name = normalize_hook_path(input);
    auto dot = name.find_last_of('.');
    if (dot == std::string::npos || !dot || dot + 1 == name.size()) return {};
    auto module = module_for(name.c_str() + dot + 1);
    if (!module) return {};
    auto vtable = *reinterpret_cast<std::uintptr_t**>(module);
    if (!vtable || vtable[8] < image_begin || vtable[8] >= image_end)
        throw std::runtime_error("unsupported native FindSlot callback");
    name.resize(dot);
    int local = -1;
    reinterpret_cast<int* (*)(void*, int*, const char*)>(vtable[8])(module, &local, name.c_str());
    if (local == -1) return {true, UINT32_MAX};
    auto first = *reinterpret_cast<unsigned*>(module + 8);
    if (local < 0 || first > UINT32_MAX - static_cast<unsigned>(local) || first + local >= total)
        throw std::runtime_error("native filename resolved outside the streaming table");
    return {true, first + static_cast<unsigned>(local)};
}
StreamingState inspect_streaming(void* pointer, unsigned index, std::uintptr_t image_begin, std::uintptr_t image_end) {
    if (!pointer) throw std::runtime_error("native streaming manager is missing");
    auto manager = static_cast<std::uint8_t*>(pointer);
    auto total = *reinterpret_cast<const unsigned*>(manager + 16);
    if (index >= total) throw std::runtime_error("streaming index exceeds entry array");
    auto entries = *reinterpret_cast<StreamEntry**>(manager);
    auto ranges = *reinterpret_cast<const ModuleRange**>(manager + 416);
    auto count = *reinterpret_cast<const std::uint16_t*>(manager + 424);
    if (!entries || !ranges || !count || count > 4096)
        throw std::runtime_error("native streaming modules are not initialized");
    const ModuleRange* match = nullptr;
    unsigned previous = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (!ranges[i].module || ranges[i].end <= previous)
            throw std::runtime_error("invalid native streaming module ranges");
        previous = ranges[i].end;
        if (!match && index < ranges[i].end) match = &ranges[i];
    }
    if (!match) throw std::runtime_error("streaming index exceeds registered modules");
    auto first = *reinterpret_cast<const unsigned*>(match->module + 8);
    if (index < first) throw std::runtime_error("streaming index is outside its module");
    auto vtable = *reinterpret_cast<const std::uintptr_t**>(match->module);
    if (!vtable) throw std::runtime_error("native streaming module has no vtable");
    auto refs = vtable[25], object = vtable[14];
    if (refs < image_begin || refs >= image_end || object < image_begin || object >= image_end || !refs || !object)
        throw std::runtime_error("unsupported native streaming module callbacks");
    auto local = index - first;
    StreamingState result;
    result.handle = std::atomic_ref(entries[index].handle).load(std::memory_order_acquire);
    result.flags = std::atomic_ref(entries[index].flags).load(std::memory_order_acquire);
    result.references = reinterpret_cast<References>(refs)(match->module, local);
    if (result.references < 0) throw std::runtime_error("negative native streaming reference count");
    result.resident = reinterpret_cast<Object>(object)(match->module, local) != nullptr;
    return result;
}
bool drain_streaming(void* manager, std::span<const unsigned> indices, std::uintptr_t image_begin,
                     std::uintptr_t image_end, Remove remove) {
    for (auto index : indices) inspect_streaming(manager, index, image_begin, image_end);
    bool ready = true;
    for (auto index : indices) {
        auto state = inspect_streaming(manager, index, image_begin, image_end);
        // Preserve force/request owners too; cancellation uses a wider mask than loaded removal.
        if ((state.flags & 3) && !state.references && !(state.flags & 0xfbfffc)) remove(manager, index);
        // Native cancellation can return success while status is still loading; query again.
        ready = inspect_streaming(manager, index, image_begin, image_end).unloaded() && ready;
    }
    return ready;
}
std::vector<std::uint32_t> archive_entries(void* pointer, std::span<const std::uint8_t> archives,
                                           std::uint16_t archive) {
    if (!pointer || archives.size() % 104 || archive >= archives.size() / 104)
        throw std::runtime_error("invalid native streaming archive");
    auto manager = static_cast<std::uint8_t*>(pointer);
    auto entries = *reinterpret_cast<const StreamEntry**>(manager);
    auto count = *reinterpret_cast<const unsigned*>(manager + 16);
    auto sentinel = *reinterpret_cast<const unsigned*>(manager + 472);
    if (!entries || count > 0x1000000) throw std::runtime_error("invalid native streaming entry array");
    std::vector<std::uint32_t> result;
    for (unsigned i = 0; i < count; ++i) {
        if (i == sentinel) continue;
        auto handle = entries[i].handle;
        if ((handle & 0xc0000000) == 0x80000000) {
            auto indirect = handle & 0x3fffffff;
            if (indirect >= archives.size() / 104)
                throw std::runtime_error("invalid indirect streaming archive handle");
            std::memcpy(&handle, archives.data() + 104ull * indirect + 88, sizeof(handle));
        }
        if (handle && handle != UINT32_MAX && (handle >> 16) == archive) result.push_back(i);
    }
    return result;
}
constexpr std::size_t image_size = 95703552;
std::uint8_t* streaming_pool_entry(std::uint8_t* module, unsigned index, unsigned minimum_stride) {
    if (!module) throw std::runtime_error("missing streaming pool");
    auto data = *reinterpret_cast<std::uint8_t**>(module + 64);
    auto valid = *reinterpret_cast<std::uint8_t**>(module + 72);
    auto capacity = *reinterpret_cast<unsigned*>(module + 80);
    auto stride = *reinterpret_cast<unsigned*>(module + 84);
    if (!data || !valid || index >= capacity || capacity > 0x1000000 || stride < minimum_stride || stride > 4096 ||
        (valid[index] & 0x80))
        throw std::runtime_error("streaming resource is not registered");
    return data + std::size_t(index) * stride;
}
MapTypeBinding map_type_binding(std::uint8_t* module, unsigned owner) {
    if (!module || owner > 0xfff) throw std::runtime_error("invalid map type owner");
    auto first = *reinterpret_cast<unsigned*>(module + 8);
    if (first > UINT32_MAX - owner) throw std::runtime_error("map type streaming index overflow");
    auto entry = streaming_pool_entry(module, owner, 32);
    return {first + owner, *reinterpret_cast<unsigned*>(entry + 12), *reinterpret_cast<std::uint16_t*>(entry + 16),
            entry};
}
bool release_map_type(const MapTypeBinding& binding, const std::function<StreamingState()>& inspect,
                      const std::function<void(bool)>& reference, const std::function<void()>& remove) {
    if (!binding.entry || !(binding.flags & 4) || *reinterpret_cast<std::uint16_t*>(binding.entry + 18))
        throw std::runtime_error("cloud type release requires a permanent YTYP without parents");
    auto state = inspect();
    if (state.unloaded()) return true;
    if (!state.handle || state.handle == UINT32_MAX)
        throw std::runtime_error("cloud YTYP has no registered streaming handle");
    if ((state.flags & 3) != 1 || (state.flags & 0xfbfffc) || state.references > 1) return false;
    auto contents = *reinterpret_cast<void**>(binding.entry);
    if (state.references != 1 || !state.resident || !contents)
        throw std::runtime_error("cloud YTYP loader ownership is inconsistent");
    reference(false);
    bool released = true;
    auto restore = [&] {
        if (released && *reinterpret_cast<void**>(binding.entry) == contents) {
            released = false;
            reference(true);
        }
    };
    try {
        remove();
        state = inspect();
        if (state.unloaded()) return true;
        restore();
        if ((state.flags & 3) != 1 || !state.resident || *reinterpret_cast<void**>(binding.entry) != contents)
            throw std::runtime_error("cloud YTYP removal left an inconsistent resource state");
        return false;
    } catch (...) {
        restore();
        throw;
    }
}
struct ArchetypeNode {
    unsigned hash, model;
    const ArchetypeNode* next;
};
static_assert(sizeof(ArchetypeNode) == 16);
std::vector<ArchetypeBinding> archetype_bindings(std::span<const ArchetypeNode* const> buckets,
                                                 std::span<const std::uint8_t> pool, std::size_t stride,
                                                 std::span<const unsigned> valid, std::uint16_t owner) {
    if (owner > 0xfff || stride < sizeof(void*) || stride > 4096 || pool.size() % stride ||
        pool.size() / stride > 65536 || valid.size() < (pool.size() / stride + 31) / 32)
        throw std::runtime_error("invalid native archetype pool");
    std::unordered_set<const ArchetypeNode*> visited;
    std::unordered_set<unsigned> names, indices;
    std::vector<ArchetypeBinding> result;
    for (std::size_t bucket = 0; bucket < buckets.size(); ++bucket) {
        names.clear();
        for (auto node = buckets[bucket]; node; node = node->next) {
            if (!visited.insert(node).second || visited.size() > 65536 || node->hash % buckets.size() != bucket)
                throw std::runtime_error("invalid native archetype hash chain");
            auto first = names.insert(node->hash).second;
            if (((node->model >> 16) & 0xfff) != owner) continue;
            auto index = static_cast<std::uint16_t>(node->model);
            if (!first || index >= pool.size() / stride || !(valid[index / 32] & (1u << (index % 32))) ||
                !indices.insert(index).second)
                throw std::runtime_error("cloud archetype is shadowed or has an invalid model slot");
            std::uint8_t* object = nullptr;
            std::memcpy(&object, pool.data() + index * stride, sizeof(object));
            if (!object || *reinterpret_cast<const unsigned*>(object + 24) != node->hash ||
                *reinterpret_cast<const std::uint16_t*>(object + 108) != index ||
                bool(object[83] & 0x80) != bool(node->model & 0x10000000))
                throw std::runtime_error("native archetype registration changed");
            result.push_back({node->hash, index, bool(node->model & 0x10000000), object});
        }
    }
    return result;
}
}  // namespace
NativeStreaming::NativeStreaming(std::uint8_t* image) : image_(image) {
    if (!image) throw std::runtime_error("streaming requires a verified game image");
    struct Guard {
        std::size_t rva, size;
        const char* sha;
    };
    for (const auto& guard :
         std::array{Guard{0xce5bf0, 123, "fd9762abb9592a4fc698d7c1de90488a5b86a7816eeedc3cbaa51af537ebfb51"},
                    Guard{0x15b180, 149, "36a394d0d07224078157a9b4bee2b53c037ff6a948776b67f57ab42d0444a10b"},
                    Guard{0x2b790, 168, "53ed29e2dbe3b3b693d47bc945d6f5eb4fd355ad9852f3b39a749f9bcebe9bb9"},
                    Guard{0x272f0, 40, "7625fda6121e410b5ba781077e7300beb814fc09178d8683208828c395fd4e73"},
                    Guard{0x276a0, 111, "be758a20517d3d5c0abbbc657b2111803bf2c8a0f45dd98edcac702f34a416a7"},
                    Guard{0xcea490, 30, "c384d76f56d7897fe55bb7cdf1ab2f1547ab1d139777fe4d7fb6b7f4cada18ad"},
                    Guard{0x937770, 422, "859532ed6cf26f1607f7b76cbe97d754c86b04246b8c362074ca4a388d6a87d6"},
                    Guard{0xfe9a70, 144, "94cac66bba127bf9eb0af758c33efd4bbea77c4bf6e78942e237432b08c60be7"},
                    Guard{0xfe8090, 239, "074e97ab54495ef56d749bc2862d7e48a2825f76ae4c1a580bd57c454b0f4eda"},
                    Guard{0xce3bb0, 483, "302a206d2a1422bd4d997a645ba91607ad12f5733e205f472dbfc094779b6f69"},
                    Guard{0xce4cd0, 1315, "1d6f12f657cfdd1b7a9790ab3c0359cc93deadf0b6e55a07029677ad4a03c715"},
                    Guard{0xcebba0, 105, "b01232c700a43806381337d347d9730f4acd9bf55c7253f26e8c3909367a2c8b"}})
        if (!native_ui::function_matches(image, guard.rva, guard.size, guard.sha))
            throw std::runtime_error("unsupported native streaming function");
}
StreamingState NativeStreaming::inspect(std::uint32_t index) const {
    auto begin = reinterpret_cast<std::uintptr_t>(image_);
    return inspect_streaming(image_ + 0x42f9e48, index, begin, begin + image_size);
}
StreamingState NativeStreaming::inspect_drawable(std::uint32_t index) const {
    auto module = image_ + 0x3ed6268;
    auto first = *reinterpret_cast<unsigned*>(module + 8);
    if (*reinterpret_cast<std::uint8_t**>(module) != image_ + 0x2611d80 || index < first)
        throw std::runtime_error("unsupported cloud drawable module or index");
    streaming_pool_entry(module, index - first, 32);
    return inspect(index);
}
StreamingFileBinding NativeStreaming::file(std::string_view name) const {
    auto begin = reinterpret_cast<std::uintptr_t>(image_);
    return find_streaming_file(name, *reinterpret_cast<unsigned*>(image_ + 0x42f9e58), begin, begin + image_size,
                               [this](const char* extension) {
                                   return reinterpret_cast<std::uint8_t* (*)(void*, const char*)>(image_ + 0xce5bf0)(
                                       image_ + 0x42f9fe0, extension);
                               });
}
std::vector<std::uint32_t> NativeStreaming::archive_entries(std::uint16_t archive) const {
    auto records = *reinterpret_cast<const std::uint8_t**>(image_ + 0x42f9bd0);
    auto count = *reinterpret_cast<const std::uint16_t*>(image_ + 0x42f9bd8);
    if (!records) throw std::runtime_error("native streaming archives are not initialized");
    return sandloader::archive_entries(image_ + 0x42f9e48, {records, 104ull * count}, archive);
}
std::vector<ArchetypeBinding> NativeStreaming::archetypes(std::uint16_t map_type) const {
    auto buckets = *reinterpret_cast<const ArchetypeNode* const**>(image_ + 0x444aff0);
    auto count = *reinterpret_cast<const std::uint16_t*>(image_ + 0x444aff8);
    auto pool = *reinterpret_cast<const std::uint8_t**>(image_ + 0x444af90);
    auto capacity = *reinterpret_cast<const unsigned*>(image_ + 0x444af98);
    auto stride = *reinterpret_cast<const std::size_t*>(image_ + 0x444afa8);
    auto valid = *reinterpret_cast<const unsigned**>(image_ + 0x444afc0);
    if (!buckets || !count || !pool || !valid || !capacity || capacity > 65536 || stride < 8 || stride > 4096)
        throw std::runtime_error("native archetype registry is unavailable");
    return archetype_bindings({buckets, count}, {pool, capacity * stride}, stride, {valid, (capacity + 31) / 32},
                              map_type);
}
MapTypeBinding NativeStreaming::map_type(std::uint16_t owner) const {
    auto module = image_ + 0x3ed6620;
    if (*reinterpret_cast<std::uint8_t**>(module) != image_ + 0x2612380)
        throw std::runtime_error("unsupported map type streaming module");
    return map_type_binding(module, owner);
}
void NativeStreaming::clear_cloud_request(std::uint32_t index) const {
    inspect(index);
    reinterpret_cast<void (*)(void*, unsigned, unsigned)>(image_ + 0xcebba0)(image_ + 0x42f9e48, index, 3);
}
bool NativeStreaming::release_map_type(std::uint16_t owner) const {
    auto binding = map_type(owner);
    auto module = image_ + 0x3ed6620;
    auto vtable = *reinterpret_cast<std::uint8_t***>(module);
    if (vtable[9] != image_ + 0x937770 || vtable[22] != image_ + 0x272f0 || vtable[23] != image_ + 0x276a0 ||
        !*reinterpret_cast<unsigned*>(image_ + 0x42f9e50))
        throw std::runtime_error("cloud YTYP release callbacks or streaming manager changed");
    return sandloader::release_map_type(
        binding,
        [&] {
            auto current = map_type(owner);
            if (current.entry != binding.entry || current.name != binding.name ||
                current.streaming_index != binding.streaming_index || current.flags != binding.flags)
                throw std::runtime_error("cloud YTYP catalog changed during release");
            return inspect(binding.streaming_index);
        },
        [&](bool add) {
            reinterpret_cast<void (*)(void*, unsigned, int)>(image_ + (add ? 0x272f0 : 0x276a0))(module, owner, 2);
        },
        [&] { reinterpret_cast<Remove>(image_ + 0xce4cd0)(image_ + 0x42f9e48, binding.streaming_index); });
}
bool NativeStreaming::drain(std::span<const std::uint32_t> indices) const {
    auto begin = reinterpret_cast<std::uintptr_t>(image_);
    return drain_streaming(image_ + 0x42f9e48, indices, begin, begin + image_size,
                           reinterpret_cast<Remove>(image_ + 0xce4cd0));
}
}  // namespace sandloader
