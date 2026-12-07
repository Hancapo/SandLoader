// Internal types and helpers shared by loose DLC packing, the RPF7 writer and the Enhanced archive rebuild.
#pragma once
#include "sandloader/loose_dlc.hpp"
#include <cstring>
#include <map>
#include <memory>

namespace sandloader::loose_dlc_detail {
constexpr unsigned max_nesting = 32;
constexpr char meta_name[] = "build.txt";

inline std::uint32_t u32(std::span<const std::uint8_t> bytes, std::size_t at) {
    std::uint32_t value;
    std::memcpy(&value, bytes.data() + at, 4);
    return value;
}
inline std::uint32_t narrow32(std::uint64_t value, std::string_view what) {
    if (value > UINT32_MAX) throw std::runtime_error(std::string(what) + " exceeds 4 GiB");
    return static_cast<std::uint32_t>(value);
}
inline std::uint32_t sector(std::uint64_t offset) {
    if (offset % 512 || offset / 512 >= 0x7fffff)
        throw std::runtime_error("archive data exceeds the RPF7 offset range (about 4 GiB)");
    return static_cast<std::uint32_t>(offset / 512);
}
struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    ~Handle() {
        if (value != INVALID_HANDLE_VALUE) CloseHandle(value);
    }
};

// The pack as a tree: folders, <name>.rpf folders (nested archives) and files. Children keep insertion order;
// the archive layout sorts them.
struct Node {
    enum class Kind { file, directory, archive };
    std::string name;
    Kind kind = Kind::directory;
    const Override* file = nullptr;
    std::vector<Node> children;
    std::map<std::string, std::size_t> index;
};

using Inputs = std::map<const Override*, VerifiedFile>;
// Members converted for Enhanced (convert.hpp): their bytes replace the file in the archive.
using Converted = std::map<const Override*, Bytes>;
struct Payload {
    std::uint64_t offset = 0, length = 0;
    const Override* file = nullptr;    // null: children[child]
    const Bytes* converted = nullptr;  // written instead of copying file
    std::size_t child = 0;
    const fs::path* range = nullptr;  // rebuilt archives: length bytes at range_offset of this file instead
    std::uint64_t range_offset = 0;
};
struct Plan {
    Bytes header;                   // encoded entry and name tables (NG)
    std::vector<Payload> payloads;  // ascending offsets
    std::vector<Plan> children;
    std::uint64_t length = 0;
};
Bytes prefix(const fs::path& path);
Plan plan(const Node& archive, const std::string& leaf, const Inputs& inputs, const Converted& converted,
          const Crypto& crypto, bool enhanced, std::size_t& archives);

class Output {
public:
    explicit Output(const fs::path& path);
    void write(std::span<const std::uint8_t> bytes);
    void pad(std::uint64_t to);
    void copy(const Override& file, std::uint64_t length);
    void copy_range(const fs::path& path, std::uint64_t offset, std::uint64_t length);
    std::uint64_t position() const { return written_ + buffer_.size(); }
    std::string finish();

private:
    void flush();
    Handle file_;
    Bytes buffer_, chunk_;
    Sha256 hash_;
    std::uint64_t written_ = 0;
    std::map<std::wstring, std::unique_ptr<Handle>> inputs_;
};
void emit(const Plan& plan, Output& out, std::uint64_t base);

void add_u64(Sha256& hash, std::uint64_t value);
void add_text(Sha256& hash, std::string_view text);
struct Meta {
    std::string key, archive, sha256;
    std::uint64_t bytes = 0, converted = 0, unconverted = 0;
};
std::string meta_text(const Meta& meta);
std::string rebuilt_meta_text(const Meta& meta);
std::optional<Meta> read_meta(const fs::path& path, std::uint32_t expected = loose_dlc_format);
fs::path temporary(const fs::path& target);
void publish(const fs::path& temp, const fs::path& target);
void record(const fs::path& folder, const std::string& text, std::string_view what);
}  // namespace sandloader::loose_dlc_detail
