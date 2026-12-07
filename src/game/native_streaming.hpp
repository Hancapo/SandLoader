#pragma once
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace sandloader {
struct StreamingState {
    std::uint32_t handle = 0, flags = 0;
    std::int32_t references = 0;
    bool resident = false;
    bool unloaded() const { return !(flags & 0xfbffff) && !references && !resident; }
};
struct ArchetypeBinding {
    std::uint32_t name;
    std::uint16_t model_index;
    bool streamed;
    // Borrowed while the caller suspends catalog mutation and retains the owning type file.
    std::uint8_t* object;
};
struct MapTypeBinding {
    std::uint32_t streaming_index, name;
    std::uint16_t flags;
    // Borrowed only while the map-type catalog is suspended.
    std::uint8_t* entry;
};
struct StreamingFileBinding {
    bool supported = false;
    std::uint32_t index = UINT32_MAX;
};
// Called at the native safe boundary with requests for these resources suspended.
class NativeStreaming {
    std::uint8_t* image_;

public:
    explicit NativeStreaming(std::uint8_t* verified_image);
    StreamingState inspect(std::uint32_t index) const;
    StreamingState inspect_drawable(std::uint32_t index) const;
    // Looks up an existing slot without registering or allocating a resource ID.
    StreamingFileBinding file(std::string_view archive_relative_name) const;
    // Includes every registered resource type, not just drawable names from cloud layers.
    std::vector<std::uint32_t> archive_entries(std::uint16_t archive) const;
    std::vector<ArchetypeBinding> archetypes(std::uint16_t map_type) const;
    MapTypeBinding map_type(std::uint16_t owner) const;
    // Releases only cloud-owned required/force flags; callers must establish ownership.
    void clear_cloud_request(std::uint32_t index) const;
    // After consumers retire and owned request flags clear, release the permanent
    // YTYP loader reference and remove its contents. Keeps archetype IDs/models.
    // False waits for other refs/IO or a failed removal; never steals those refs.
    bool release_map_type(std::uint16_t owner) const;
    // One nonblocking pass. False means references, IO, or native unload are still pending.
    bool drain(std::span<const std::uint32_t> indices) const;
};
}  // namespace sandloader
