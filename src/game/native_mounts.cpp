#include "native_mounts.hpp"
#include "core/native_ui.hpp"
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <unordered_map>

namespace sandloader {
namespace {
using Address = std::uintptr_t;
struct Mount {
    Address path;
    std::uint16_t read_only, length;
    std::uint32_t padding;
    Address devices;
    std::uint16_t count, capacity;
    std::uint32_t padding2;
    std::int16_t colon;
    std::uint8_t padding3[6];
};
static_assert(sizeof(Mount) == 40 && offsetof(Mount, devices) == 16 && offsetof(Mount, colon) == 32);
void copy_memory(Address address, void* destination, std::size_t size) {
    SIZE_T copied = 0;
    if (!address || size > UINTPTR_MAX - address ||
        !ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address), destination, size, &copied) ||
        copied != size)
        throw std::runtime_error("cannot read native file mount state");
}
template <class T>
T field(Address address) {
    T value{};
    copy_memory(address, &value, sizeof(value));
    return value;
}
std::string native_string(Address address, std::size_t length) {
    if (!length || length >= 256) throw std::runtime_error("invalid native mount path length");
    std::string text(length + 1, '\0');
    copy_memory(address, text.data(), text.size());
    if (text.back() != 0 || text.find('\0') != length) throw std::runtime_error("invalid native mount path string");
    text.pop_back();
    return normalize_hook_path(text);
}
std::string checked_path(std::string text) {
    if (text.empty() || text.size() >= 256 || text.find('\0') != std::string::npos)
        throw std::runtime_error("empty, oversized or NUL native mount path");
    text = normalize_hook_path(text);
    for (const auto& part : fs::path(text))
        if (part == "." || part == "..") throw std::runtime_error("relative traversal in native mount path");
    return text;
}
struct Device {
    bool archive, local;
    Address parent;
    std::string path;
    std::int32_t offset;
};
class MountReader {
    Address image_;
    std::string root_;
    std::unordered_map<Address, Device> devices_;
    const Device& device(Address pointer) {
        auto found = devices_.find(pointer);
        if (found != devices_.end()) return found->second;
        auto vtable = field<Address>(pointer);
        Device value{};
        if (vtable == image_ + 0x2489490 || vtable == image_ + 0x25ef2a0) {
            value.parent = field<Address>(pointer + 8);
            std::array<char, 256> path{};
            copy_memory(pointer + 16, path.data(), path.size());
            auto end = std::find(path.begin(), path.end(), '\0');
            if (end == path.end()) throw std::runtime_error("unterminated native relative mount");
            value.path = checked_path(std::string(path.begin(), end));
            value.offset = field<std::int32_t>(pointer + 272);
        } else if (vtable == image_ + 0x2488e90) {
            value.archive = true;
            value.parent = field<Address>(pointer + 88);
            auto length = field<std::uint16_t>(pointer + 144), capacity = field<std::uint16_t>(pointer + 146);
            if (capacity <= length) throw std::runtime_error("invalid native archive name storage");
            value.path = checked_path(native_string(field<Address>(pointer + 136), length));
            value.offset = field<std::int32_t>(pointer + 96);
        } else if (vtable == image_ + 0x24892c0)
            value.local = true;
        else
            throw std::runtime_error(std::format("unsupported native mount device vtable {:x}", vtable));
        return devices_.emplace(pointer, std::move(value)).first->second;
    }
    std::string relative_to_root(std::string path) const {
        if (fs::path(path).is_absolute()) {
            if (!path.starts_with(root_ + "/")) throw std::runtime_error("native file is outside the game directory");
            path.erase(0, root_.size() + 1);
        } else if (path.find(':') != std::string::npos || path.front() == '/')
            throw std::runtime_error("unsupported native physical path");
        return checked_path(std::move(path));
    }

public:
    MountReader(Address image, const fs::path& root)
        : image_(image), root_(normalize(trace_path(fs::absolute(root)))) {}
    std::string archive_path(Address pointer, const std::string& path, unsigned depth = 0) {
        if (depth >= 32) throw std::runtime_error("native mount chain exceeds 32 devices");
        // Copy: recursive traversal can grow the device cache.
        auto value = device(pointer);
        if (value.local) {
            auto colon = path.find(':');
            // The Win32 device cannot open an untranslated virtual mount name.
            if (colon != std::string::npos && colon != 1) return {};
            return relative_to_root(path);
        }
        if (value.offset < 0 || static_cast<std::size_t>(value.offset) > path.size())
            throw std::runtime_error("invalid native mount filename offset");
        auto suffix = path.substr(value.offset);
        if (!value.archive) {
            auto translated = value.path + suffix;
            if (translated.size() >= 256) throw std::runtime_error("native relative mount path exceeds 255 bytes");
            return archive_path(value.parent, translated, depth + 1);
        }
        std::string archive = value.path;
        auto colon = archive.find(':');
        if (colon != std::string::npos && colon != 1)
            archive = archive_path(value.parent, archive, depth + 1);
        else
            archive = relative_to_root(std::move(archive));
        if (!archive.ends_with(".rpf")) throw std::runtime_error("native archive path does not name an RPF");
        return checked_path(archive + "/" + suffix);
    }
    std::string archive_of(Address pointer) {
        auto value = device(pointer);
        if (!value.archive) throw std::runtime_error("native device is not an archive");
        auto archive = value.path;
        auto colon = archive.find(':');
        archive = colon != std::string::npos && colon != 1 ? archive_path(value.parent, archive, 1)
                                                           : relative_to_root(std::move(archive));
        if (!archive.ends_with(".rpf")) throw std::runtime_error("native archive path does not name an RPF");
        return archive;
    }
};
std::vector<std::vector<std::string>> capture_locked(Address image, const fs::path& root,
                                                     std::span<const std::string> inputs) {
    auto count = field<std::uint16_t>(image + 0x2c06a10);
    auto array = field<Address>(image + 0x2c06a08);
    std::vector<Mount> mounts(count);
    if (count) copy_memory(array, mounts.data(), mounts.size() * sizeof(Mount));
    std::vector<std::string> prefixes;
    prefixes.reserve(count);
    for (const auto& mount : mounts) {
        if (mount.count > mount.capacity) throw std::runtime_error("invalid native device array");
        prefixes.push_back(mount.length ? native_string(mount.path, mount.length) : std::string{});
    }
    bool longest = field<std::uint8_t>(image + 0x286aa58) != 0;
    MountReader reader(image, root);
    std::vector<std::vector<std::string>> result;
    result.reserve(inputs.size());
    for (const auto& input : inputs) {
        auto path = checked_path(input);
        auto colon = path.find(':');
        auto scheme = path.substr(0, colon);
        if (scheme != "common" && scheme != "commoncrc" && scheme != "platform" && scheme != "platformcrc")
            throw std::runtime_error("unsupported live file mount: " + scheme);
        if (path.substr(colon, 2) != ":/") throw std::runtime_error("invalid live file virtual path");
        std::vector<std::size_t> selected;
        for (std::size_t i = 0; i < mounts.size(); ++i) {
            if (mounts[i].colon != colon || !path.starts_with(prefixes[i])) continue;
            if (!longest)
                selected.push_back(i);
            else if (selected.empty() || mounts[i].length > mounts[selected.front()].length)
                selected = {i};
        }
        std::vector<std::string> paths;
        for (auto i = selected.rbegin(); i != selected.rend(); ++i) {
            const auto& mount = mounts[*i];
            std::vector<Address> devices(mount.count);
            if (mount.count) copy_memory(mount.devices, devices.data(), devices.size() * sizeof(Address));
            for (auto p = devices.rbegin(); p != devices.rend(); ++p) {
                auto candidate = reader.archive_path(*p, path);
                if (!candidate.empty() && std::find(paths.begin(), paths.end(), candidate) == paths.end())
                    paths.push_back(std::move(candidate));
            }
        }
        if (paths.empty()) throw std::runtime_error("no supported native archive mounts for " + path);
        result.push_back(std::move(paths));
    }
    return result;
}
}  // namespace
NativeMounts::NativeMounts(std::uint8_t* image, fs::path root) : image_(image), root_(std::move(root)) {
    if (!image) throw std::runtime_error("native mounts require a verified game image");
    struct Guard {
        std::size_t rva, size;
        const char* sha;
    };
    for (const auto& guard :
         std::array{Guard{0x106670, 148, "7dd2aa58fb37c6bb040576284a14314554ae6f7b5d63b7b7b9ad6040e7b78141"},
                    Guard{0x10af20, 488, "56a57e773572b4c8e01bf3cd2cd1425ba23e3bf7d93b4520ea0d80435a292577"},
                    Guard{0x10bc10, 432, "6751552597c4a5b852a450bfb4fc6153f20100b447018f8f0e9d33ecb3906699"},
                    Guard{0x10caf0, 1731, "0a7790b84b3a4bfb0db33e27f2af688800953763d13381f2d114d64efbb2cee4"},
                    Guard{0x109b20, 154, "1b70096cafd582ec3e26314971556a5a83355fe97cca8d8600f3cade7c0a37af"},
                    Guard{0x106710, 117, "5792fe206519084523c69df6fb166044f332c180b05fc7e9015afa4abf32af32"},
                    Guard{0x10f210, 1012, "90a6a0487bd0efc27e5ff7dca09afcfa9ed101ca8eee972b69e37ee79deec9b3"},
                    Guard{0x10f610, 63, "686803ee0af637973bec5e2dd1dbe51d63da8ac3cecb49c5ff011345a24c5daa"},
                    Guard{0x110580, 12, "663531663f55096410aee4fb3a5e1c229424c6a547d24340f89c47000c16e609"},
                    Guard{0xaa02e0, 167, "90db60bffa7a2003bf7de79255bd47010f1bce76b657f2876ba09e78d087d195"},
                    Guard{0x1388f0, 14, "e3b40d5d969e7632142454ccee1e0bb3c8bc529a19475beff0183b5d47d29af4"},
                    Guard{0x138920, 14, "c572addf33ff7aa58dc9f7db881040a6ff8a32a80f03c8aeea9fc40bf36e25e7"}})
        if (!native_ui::function_matches(image, guard.rva, guard.size, guard.sha))
            throw std::runtime_error(std::format("unsupported native mount function RVA {:x}", guard.rva));
}
std::string NativeMounts::archive_path(const void* packfile) const {
    if (!packfile) throw std::runtime_error("native archive has no packfile");
    using Lock = void (*)(void*);
    auto token = image_ + 0x2c06a30;
    auto leave = reinterpret_cast<Lock>(image_ + 0x138920);
    reinterpret_cast<Lock>(image_ + 0x1388f0)(token);
    struct Unlock {
        Lock leave;
        void* token;
        ~Unlock() { leave(token); }
    } unlock{leave, token};
    return MountReader(reinterpret_cast<Address>(image_), root_).archive_of(reinterpret_cast<Address>(packfile));
}
std::vector<std::vector<std::string>> NativeMounts::paths(std::span<const std::string> inputs) const {
    using Lock = void (*)(void*);
    auto token = image_ + 0x2c06a30;
    auto leave = reinterpret_cast<Lock>(image_ + 0x138920);
    reinterpret_cast<Lock>(image_ + 0x1388f0)(token);
    struct Unlock {
        Lock leave;
        void* token;
        ~Unlock() { leave(token); }
    } unlock{leave, token};
    return capture_locked(reinterpret_cast<Address>(image_), root_, inputs);
}
}  // namespace sandloader
