#pragma once
#include <cstdint>
#include <memory>
#include <span>

namespace sandloader {
void validate_cloud_archetype(const std::uint8_t* image, const std::uint8_t* definition);
// Caller owns a suspended catalog epoch and drains model/render consumers for the
// entire lifetime, including destruction. Definitions are placed native base
// drawable archetypes without extensions; their resource must survive construction.
// Physical resource registration/pool storage must stay stable until destruction.
class NativeArchetypeChange {
    struct Impl;
    std::unique_ptr<Impl> impl_;

public:
    NativeArchetypeChange(std::uint8_t* verified_image, std::uint16_t owner,
                          std::span<std::uint8_t* const> definitions);
    ~NativeArchetypeChange();
    NativeArchetypeChange(const NativeArchetypeChange&) = delete;
    NativeArchetypeChange& operator=(const NativeArchetypeChange&) = delete;
    void commit();
    void rollback();
};
}  // namespace sandloader
