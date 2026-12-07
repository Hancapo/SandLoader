#include "native_ui.hpp"
#include "sandloader/rpf.hpp"
#include <bcrypt.h>
#include <array>
#include <algorithm>
#include <cstring>
#include <cwctype>
#include <format>
#include <map>
#include <mutex>

namespace sandloader::native_ui {
namespace {
struct Hook {
    const std::uint8_t* address;
    std::size_t size;
    std::string original, patched;
    void* replacement;
};
std::mutex hooks_mutex;
std::vector<Hook> hooks;
bool read(const void* address, std::span<std::uint8_t> bytes) {
    SIZE_T copied = 0;
    return ReadProcessMemory(GetCurrentProcess(), address, bytes.data(), bytes.size(), &copied) &&
           copied == bytes.size();
}
bool jumps_to(const std::uint8_t* address, std::span<const std::uint8_t> bytes, void* replacement) {
    if (bytes.size() < 5 || bytes[0] != 0xe9) return false;
    std::int32_t offset = 0;
    std::memcpy(&offset, bytes.data() + 1, sizeof(offset));
    auto destination = reinterpret_cast<std::uintptr_t>(address) + 5 + offset;
    if (destination == reinterpret_cast<std::uintptr_t>(replacement)) return true;
    std::array<std::uint8_t, 14> relay{};
    if (!read(reinterpret_cast<void*>(destination), relay) || relay[0] != 0xff || relay[1] != 0x25 || relay[2] ||
        relay[3] || relay[4] || relay[5])
        return false;
    std::uintptr_t target = 0;
    std::memcpy(&target, relay.data() + 6, sizeof(target));
    return target == reinterpret_cast<std::uintptr_t>(replacement);
}
bool matches_hook(const Hook& hook, std::span<const std::uint8_t> bytes) {
    return sha256(bytes) == hook.patched && jumps_to(hook.address, bytes, hook.replacement);
}
// Streams the file through CNG so a ~100 MB executable is not held in memory.
std::string file_sha256(const fs::path& path) {
    auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                            FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        throw std::runtime_error(std::format("cannot open executable win32={}", GetLastError()));
    struct File {
        HANDLE value;
        ~File() { CloseHandle(value); }
    } close{file};
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
        throw std::runtime_error("SHA-256 provider unavailable");
    struct Provider {
        BCRYPT_ALG_HANDLE value;
        ~Provider() { BCryptCloseAlgorithmProvider(value, 0); }
    } provider{algorithm};
    BCRYPT_HASH_HANDLE handle = nullptr;
    if (BCryptCreateHash(algorithm, &handle, nullptr, 0, nullptr, 0, 0) < 0)
        throw std::runtime_error("SHA-256 initialization failed");
    struct Hash {
        BCRYPT_HASH_HANDLE value;
        ~Hash() { BCryptDestroyHash(value); }
    } hash{handle};
    Bytes buffer(1 << 20);
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr))
            throw std::runtime_error(std::format("cannot read executable win32={}", GetLastError()));
        if (!read) break;
        if (BCryptHashData(handle, buffer.data(), read, 0) < 0) throw std::runtime_error("SHA-256 failed");
    }
    std::array<UCHAR, 32> digest{};
    if (BCryptFinishHash(handle, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0)
        throw std::runtime_error("SHA-256 failed");
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(64);
    for (auto b : digest) {
        result += digits[b >> 4];
        result += digits[b & 15];
    }
    return result;
}
// Reads VS_FIXEDFILEINFO from the already-loaded process image; other paths are not mapped just for a version.
std::string running_version(const fs::path& executable) {
    wchar_t own[32768]{};
    auto length = GetModuleFileNameW(nullptr, own, 32768);
    if (!length || length == 32768 || _wcsicmp(own, executable.c_str()) != 0) return {};
    auto module = GetModuleHandleW(nullptr);
    auto resource = FindResourceW(module, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(16));
    auto loaded = resource ? LoadResource(module, resource) : nullptr;
    auto bytes = loaded ? static_cast<const std::uint8_t*>(LockResource(loaded)) : nullptr;
    auto size = resource ? SizeofResource(module, resource) : 0;
    if (!bytes) return {};
    for (DWORD offset = 0; offset + sizeof(VS_FIXEDFILEINFO) <= size && offset < 256; offset += 4) {
        VS_FIXEDFILEINFO info{};
        std::memcpy(&info, bytes + offset, sizeof(info));
        if (info.dwSignature == 0xfeef04bd)
            return std::format("{}.{}.{}.{}", HIWORD(info.dwFileVersionMS), LOWORD(info.dwFileVersionMS),
                               HIWORD(info.dwFileVersionLS), LOWORD(info.dwFileVersionLS));
    }
    return {};
}
}  // namespace
std::string sha256(std::span<const std::uint8_t> bytes) {
    std::array<UCHAR, 32> digest{};
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
        throw std::runtime_error("SHA-256 provider unavailable");
    struct Provider {
        BCRYPT_ALG_HANDLE value;
        ~Provider() { BCryptCloseAlgorithmProvider(value, 0); }
    } provider{algorithm};
    BCRYPT_HASH_HANDLE handle = nullptr;
    if (BCryptCreateHash(algorithm, &handle, nullptr, 0, nullptr, 0, 0) < 0)
        throw std::runtime_error("SHA-256 initialization failed");
    struct Hash {
        BCRYPT_HASH_HANDLE value;
        ~Hash() { BCryptDestroyHash(value); }
    } hash{handle};
    if (bytes.size() > ULONG_MAX ||
        BCryptHashData(handle, const_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(bytes.size()), 0) < 0 ||
        BCryptFinishHash(handle, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0)
        throw std::runtime_error("SHA-256 failed");
    constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(64);
    for (auto b : digest) {
        result += digits[b >> 4];
        result += digits[b & 15];
    }
    return result;
}
bool function_matches(const std::uint8_t* image, std::size_t rva, std::size_t size, std::string_view digest) {
    auto address = image + rva;
    Bytes bytes(size);
    if (!read(address, bytes)) return false;
    if (sha256(bytes) == digest) return true;
    std::lock_guard lock(hooks_mutex);
    for (const auto& hook : hooks)
        if (hook.address == address && hook.size == size && hook.original == digest) return matches_hook(hook, bytes);
    return false;
}
void remember_hook(const std::uint8_t* address, std::span<const std::uint8_t> original, std::string_view digest,
                   void* replacement) {
    Bytes bytes(original.size());
    if (original.size() < 5 || sha256(original) != digest || !read(address, bytes) ||
        !std::equal(original.begin() + 5, original.end(), bytes.begin() + 5) || !jumps_to(address, bytes, replacement))
        throw std::runtime_error("native hook body or destination differs from the verified patch");
    std::lock_guard lock(hooks_mutex);
    std::erase_if(hooks, [address](const Hook& hook) { return hook.address == address; });
    hooks.push_back({address, bytes.size(), std::string(digest), sha256(bytes), replacement});
}
bool owned_hook_matches(const std::uint8_t* address, void* replacement) {
    std::lock_guard lock(hooks_mutex);
    for (const auto& hook : hooks)
        if (hook.address == address && hook.replacement == replacement) {
            Bytes bytes(hook.size);
            return read(address, bytes) && matches_hook(hook, bytes);
        }
    return false;
}
const ExecutableIdentity& executable_identity(const fs::path& executable) {
    static std::mutex mutex;
    static std::map<std::wstring, ExecutableIdentity> identities;
    std::lock_guard lock(mutex);
    auto key = executable.lexically_normal().wstring();
    std::transform(key.begin(), key.end(), key.begin(), [](wchar_t c) { return static_cast<wchar_t>(towlower(c)); });
    if (auto found = identities.find(key); found != identities.end()) return found->second;
    ExecutableIdentity identity;
    try {
        identity.sha256 = file_sha256(executable);
    } catch (const std::exception& e) { identity.error = e.what(); }
    identity.version = running_version(executable);
    identity.supported =
        lower_ascii(trace_path(executable.filename())) == "gta5_enhanced.exe" && identity.sha256 == supported_sha256;
    return identities.emplace(std::move(key), std::move(identity)).first->second;
}
std::uint8_t* supported_image(const fs::path& executable) {
    if (!executable_identity(executable).supported) return nullptr;
    auto image = reinterpret_cast<std::uint8_t*>(GetModuleHandleW(nullptr));
    auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 4096) return nullptr;
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt->OptionalHeader.SizeOfImage != 95703552)
        return nullptr;
    return image;
}
}  // namespace sandloader::native_ui
