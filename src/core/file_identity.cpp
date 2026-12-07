#include "sandloader/file_identity.hpp"
#include <winioctl.h>
#include <bcrypt.h>
#include <algorithm>
#include <format>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace sandloader {
namespace fs = std::filesystem;
namespace {
constexpr std::int64_t racy_window = 2LL * 10'000'000;  // Two seconds in FILETIME units.
std::int64_t now() {
    FILETIME time{};
    GetSystemTimePreciseAsFileTime(&time);
    return (std::int64_t(time.dwHighDateTime) << 32) | time.dwLowDateTime;
}
std::wstring store_key(const fs::path& path) {
    auto key = fs::absolute(path).lexically_normal().wstring();
    if (!key.empty()) CharLowerBuffW(key.data(), static_cast<DWORD>(key.size()));
    return key;
}
std::string hex(std::span<const std::uint8_t> bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out;
    for (auto b : bytes) {
        out += digits[b >> 4];
        out += digits[b & 15];
    }
    return out;
}
bool unhex(std::string_view text, std::span<std::uint8_t> out) {
    if (text.size() != out.size() * 2) return false;
    auto digit = [](char c) -> int {
        return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    };
    for (std::size_t i = 0; i < out.size(); ++i) {
        const int high = digit(text[2 * i]), low = digit(text[2 * i + 1]);
        if (high < 0 || low < 0) return false;
        out[i] = static_cast<std::uint8_t>(high << 4 | low);
    }
    return true;
}
struct Handle {
    HANDLE value;
    ~Handle() {
        if (value != INVALID_HANDLE_VALUE) CloseHandle(value);
    }
};
// Readers deny writers so identity and content stay fixed while hashing; deletes/renames stay possible.
HANDLE open_pinned(const fs::path& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot open file: " + path.string());
    return file;
}
std::string hash_handle(HANDLE file, std::uint64_t size) {
    Sha256 hash;
    std::vector<std::uint8_t> buffer(1 << 20);
    for (std::uint64_t offset = 0; offset < size;) {
        const auto count = static_cast<DWORD>(std::min<std::uint64_t>(buffer.size(), size - offset));
        OVERLAPPED at{};
        at.Offset = static_cast<DWORD>(offset);
        at.OffsetHigh = static_cast<DWORD>(offset >> 32);
        DWORD got = 0;
        if (!ReadFile(file, buffer.data(), count, &got, &at) || got != count)
            throw std::runtime_error("incomplete hash read");
        hash.add(std::span(buffer).first(got));
        offset += got;
    }
    return hash.finish();
}
}  // namespace

Sha256::Sha256() {
    if (BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
        throw std::runtime_error("SHA-256 provider unavailable");
    if (BCryptCreateHash(algorithm_, &hash_, nullptr, 0, nullptr, 0, 0) < 0) {
        BCryptCloseAlgorithmProvider(algorithm_, 0);
        throw std::runtime_error("SHA-256 initialization failed");
    }
}
Sha256::~Sha256() {
    BCryptDestroyHash(hash_);
    BCryptCloseAlgorithmProvider(algorithm_, 0);
}
void Sha256::add(std::span<const std::uint8_t> bytes) {
    // CNG takes ULONG lengths; feed larger spans in pieces.
    while (!bytes.empty()) {
        auto piece = bytes.first(std::min<std::size_t>(bytes.size(), 0x40000000));
        if (BCryptHashData(hash_, const_cast<PUCHAR>(piece.data()), static_cast<ULONG>(piece.size()), 0) < 0)
            throw std::runtime_error("SHA-256 update failed");
        bytes = bytes.subspan(piece.size());
    }
}
std::string Sha256::finish() {
    std::array<UCHAR, 32> digest{};
    if (BCryptFinishHash(hash_, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0)
        throw std::runtime_error("SHA-256 finish failed");
    return hex(digest);
}
std::string sha256(std::span<const std::uint8_t> bytes) {
    Sha256 hash;
    hash.add(bytes);
    return hash.finish();
}
std::string file_sha256(const fs::path& path) {
    Handle file{open_pinned(path)};
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.value, &size) || size.QuadPart < 0)
        throw std::runtime_error("cannot size file: " + path.string());
    return hash_handle(file.value, static_cast<std::uint64_t>(size.QuadPart));
}
FileIdentity file_identity(HANDLE file) {
    FILE_ID_INFO id{};
    FILE_BASIC_INFO basic{};
    FILE_STANDARD_INFO standard{};
    if (!GetFileInformationByHandleEx(file, FileIdInfo, &id, sizeof id) ||
        !GetFileInformationByHandleEx(file, FileBasicInfo, &basic, sizeof basic) ||
        !GetFileInformationByHandleEx(file, FileStandardInfo, &standard, sizeof standard) ||
        standard.EndOfFile.QuadPart < 0)
        throw std::runtime_error("cannot read file identity");
    FileIdentity identity;
    identity.volume = id.VolumeSerialNumber;
    std::copy_n(id.FileId.Identifier, identity.file_id.size(), identity.file_id.begin());
    identity.size = static_cast<std::uint64_t>(standard.EndOfFile.QuadPart);
    identity.write_time = basic.LastWriteTime.QuadPart;
    identity.change_time = basic.ChangeTime.QuadPart;
    // The change journal is optional; without it the times, size and file ID still identify the content version.
    alignas(8) std::array<std::uint8_t, sizeof(USN_RECORD_V2) + MAX_PATH * sizeof(WCHAR)> record{};
    DWORD returned = 0;
    if (DeviceIoControl(file, FSCTL_READ_FILE_USN_DATA, nullptr, 0, record.data(), static_cast<DWORD>(record.size()),
                        &returned, nullptr) &&
        returned >= sizeof(USN_RECORD_V2) && reinterpret_cast<const USN_RECORD_V2*>(record.data())->MajorVersion == 2)
        identity.usn = reinterpret_cast<const USN_RECORD_V2*>(record.data())->Usn;
    return identity;
}

DigestCache::DigestCache(fs::path store) : store_(std::move(store)) {
    std::ifstream input(store_, std::ios::binary);
    for (std::string line; std::getline(input, line);) {
        // digest volume file-id size write change usn recorded <TAB> utf-8 path
        const auto tab = line.find('\t');
        if (tab == std::string::npos) continue;
        std::istringstream fields(line.substr(0, tab));
        std::string digest, volume, id;
        Entry entry;
        if (!(fields >> digest >> volume >> id >> entry.identity.size >> entry.identity.write_time >>
              entry.identity.change_time >> entry.identity.usn >> entry.recorded))
            continue;
        std::array<std::uint8_t, 8> volume_bytes{};
        if (digest.size() != 64 || digest.find_first_not_of("0123456789abcdef") != std::string::npos ||
            !unhex(volume, volume_bytes) || !unhex(id, entry.identity.file_id))
            continue;
        for (auto b : volume_bytes) entry.identity.volume = entry.identity.volume << 8 | b;
        entry.digest = std::move(digest);
        const auto path = line.substr(tab + 1);
        const int length =
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), static_cast<int>(path.size()), nullptr, 0);
        if (length <= 0) continue;
        std::wstring key(static_cast<std::size_t>(length), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, path.data(), static_cast<int>(path.size()), key.data(), length);
        entries_[std::move(key)] = std::move(entry);
    }
}
VerifiedFile DigestCache::verify(const fs::path& path) {
    Handle file{open_pinned(path)};
    VerifiedFile result;
    result.identity = file_identity(file.value);
    const auto key = store_key(path);
    {
        std::lock_guard lock(mutex_);
        // A nonzero USN changes with every later write, so it alone proves the content; otherwise require the
        // last write to predate the recording by more than one timestamp tick could hide.
        if (auto found = entries_.find(key);
            found != entries_.end() && found->second.identity == result.identity &&
            (result.identity.usn != 0 || (result.identity.write_time < found->second.recorded - racy_window &&
                                          result.identity.change_time < found->second.recorded - racy_window))) {
            result.digest = found->second.digest;
            ++hits_;
            return result;
        }
    }
    const auto recorded = now();
    result.digest = hash_handle(file.value, result.identity.size);
    std::lock_guard lock(mutex_);
    entries_[key] = {result.identity, result.digest, recorded};
    ++misses_;
    dirty_ = true;
    return result;
}
void DigestCache::forget(const fs::path& path) {
    std::lock_guard lock(mutex_);
    if (entries_.erase(store_key(path))) dirty_ = true;
}
void DigestCache::save() const {
    std::string text;
    {
        std::lock_guard lock(mutex_);
        if (store_.empty() || !dirty_) return;
        for (const auto& [key, entry] : entries_) {
            std::array<std::uint8_t, 8> volume{};
            for (int i = 0; i < 8; ++i) volume[i] = static_cast<std::uint8_t>(entry.identity.volume >> (8 * (7 - i)));
            const int length =
                WideCharToMultiByte(CP_UTF8, 0, key.data(), static_cast<int>(key.size()), nullptr, 0, nullptr, nullptr);
            if (length <= 0) continue;
            std::string path(static_cast<std::size_t>(length), '\0');
            WideCharToMultiByte(CP_UTF8, 0, key.data(), static_cast<int>(key.size()), path.data(), length, nullptr,
                                nullptr);
            text += entry.digest + ' ' + hex(volume) + ' ' + hex(entry.identity.file_id) + ' ' +
                    std::to_string(entry.identity.size) + ' ' + std::to_string(entry.identity.write_time) + ' ' +
                    std::to_string(entry.identity.change_time) + ' ' + std::to_string(entry.identity.usn) + ' ' +
                    std::to_string(entry.recorded) + '\t' + path + '\n';
        }
    }
    fs::create_directories(store_.parent_path());
    // A per-process temporary keeps concurrent savers apart; the last complete rename wins.
    auto temporary = store_;
    temporary += std::format(L".{}-{}.tmp", GetCurrentProcessId(), GetCurrentThreadId());
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output.write(text.data(), static_cast<std::streamsize>(text.size())) || !output.flush()) {
            output.close();
            std::error_code ignored;
            fs::remove(temporary, ignored);
            throw std::runtime_error("cannot write digest store");
        }
    }
    if (!MoveFileExW(temporary.c_str(), store_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::error_code ignored;
        fs::remove(temporary, ignored);
        throw std::runtime_error("cannot replace digest store");
    }
}
}  // namespace sandloader
