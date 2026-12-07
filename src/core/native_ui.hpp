#pragma once
#include "sandloader/loader.hpp"

namespace sandloader::native_ui {
std::string sha256(std::span<const std::uint8_t> bytes);
// GTA5_Enhanced.exe 1.0.1158.16, the only build whose native functions are verified.
inline constexpr std::string_view supported_version = "1.0.1158.16";
inline constexpr std::string_view supported_sha256 = "69da07ff67d05e9ded11289e597e8b8dc5855b0a429c085f37d148dc267cb2c5";
struct ExecutableIdentity {
    std::string sha256;      // lowercase hex; empty when the file could not be read (see error)
    std::string version;     // file version resource of the running executable; empty for other paths
    bool supported = false;  // GTA5_Enhanced.exe with the supported SHA-256
    std::string error;
};
// Hashes each executable path once per process; concurrent callers wait for the first result.
const ExecutableIdentity& executable_identity(const fs::path& executable);
// The loaded image when executable_identity is supported and the PE header matches; otherwise nullptr.
std::uint8_t* supported_image(const fs::path& executable);
bool function_matches(const std::uint8_t* image, std::size_t rva, std::size_t size, std::string_view digest);
void remember_hook(const std::uint8_t* address, std::span<const std::uint8_t> original, std::string_view digest,
                   void* replacement);
bool owned_hook_matches(const std::uint8_t* address, void* replacement);
}  // namespace sandloader::native_ui
