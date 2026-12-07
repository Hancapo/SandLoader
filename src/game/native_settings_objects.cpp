// Staging of fixed-layout settings objects (scalar, allocated, player switch, fireFx) and their commit/rollback.
#include "native_settings_internal.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>

namespace sandloader::native_settings_detail {
void validate_settings(void* target, void* manager, void* descriptor, const Bytes& xml) {
    if (!target || !manager || !descriptor) throw std::runtime_error("native scalar settings are not initialized");
    if (xml.empty() || xml.size() > 1024 * 1024 || std::find(xml.begin(), xml.end(), 0) != xml.end())
        throw std::runtime_error("native settings XML is empty, oversized or contains NUL");
}
void parse_settings(void* object, void* manager, void* descriptor, const Bytes& xml, Initialize initialize,
                    ParseObject parse) {
    if (initialize) initialize(manager, descriptor, object);
    MemoryFile path(xml, "xml");
    if (!parse(manager, path.c_str(), "", descriptor, object, true, nullptr))
        throw std::runtime_error("native parser rejected staged settings XML");
}
NativeScalarChange stage_scalar(void* target, std::size_t size, void* manager, void* descriptor, const Bytes& xml,
                                Construct construct, Initialize initialize, ParseObject parse) {
    validate_settings(target, manager, descriptor, xml);
    // Only the three verified pointer-free settings objects use this staging path.
    if (size != 28 && size != 52 && size != 80) throw std::runtime_error("unsupported native scalar object size");
    NativeScalarChange change{target, Bytes(size), Bytes(size)};
    std::memcpy(change.before.data(), target, size);
    construct(change.after.data());
    parse_settings(change.after.data(), manager, descriptor, xml, initialize, parse);
    return change;
}
std::unique_ptr<NativeOwnedChange> stage_owned(void* target, std::size_t size, void* manager, void* descriptor,
                                               const Bytes& xml, Construct construct, Construct destroy,
                                               ParseObject parse) {
    validate_settings(target, manager, descriptor, xml);
    auto change = std::make_unique<NativeOwnedChange>(target, size, construct, destroy);
    parse_settings(change->staged_object(), manager, descriptor, xml, nullptr, parse);
    return change;
}
NativeScalarChange stage_player_switch(void* target, void* manager, void* descriptor, const Bytes& xml,
                                       Construct construct, Construct destroy, ParseObject parse) {
    validate_settings(target, manager, descriptor, xml);
    // Only the four serialized records move; active switch managers must keep their identity.
    NativeScalarChange change{static_cast<std::uint8_t*>(target) + 576, Bytes(208), Bytes(208)};
    std::memcpy(change.before.data(), change.target, change.before.size());
    alignas(16) std::array<std::uint8_t, 784> scratch{};
    struct Cleanup {
        void* object;
        Construct destroy;
        ~Cleanup() { destroy(object); }
    } cleanup{scratch.data(), destroy};
    construct(scratch.data());
    parse_settings(scratch.data(), manager, descriptor, xml, nullptr, parse);
    std::copy(scratch.begin() + 576, scratch.end(), change.after.begin());
    return change;
}
namespace {
struct FireInfo {
    float flammability, burn_time, burn_strength;
    std::uint32_t effect;
};
struct FireSettings {
    float version;
    std::array<FireInfo, 69> groups;
};
static_assert(sizeof(FireInfo) == 16 && sizeof(FireSettings) == 1108);
}  // namespace
NativeScalarChange stage_fire(void* target, std::span<const Bytes> files, const FireParser& parser) {
    if (!target) throw std::runtime_error("native fire settings are not initialized");
    NativeScalarChange change{target, Bytes(sizeof(FireSettings)), Bytes(sizeof(FireSettings))};
    std::memcpy(change.before.data(), target, change.before.size());
    FireSettings next{};
    for (const auto& file : files) {
        MemoryFile path(file, "dat");
        auto stream = parser.open(parser.asset, path.c_str(), "dat", true, 1);
        if (!stream) throw std::runtime_error("could not open staged fire settings");
        struct Cleanup {
            void* stream;
            Construct close;
            ~Cleanup() { close(stream); }
        } cleanup{stream, parser.close};
        alignas(16) std::array<std::uint8_t, 576> tokenizer{};
        std::memcpy(tokenizer.data(), &parser.tokenizer_vtable, sizeof(void*));
        parser.initialize(tokenizer.data(), "fireFx", stream);
        auto number = [&] {
            auto value = parser.number(tokenizer.data(), true);
            if (!std::isfinite(value)) throw std::runtime_error("non-finite fire setting");
            return value;
        };
        next.version = number();
        bool entries = false, ended = false;
        // Every nonempty token consumes input; the bound also prevents a stuck native tokenizer loop.
        for (std::size_t i = 0; i <= file.size(); ++i) {
            char token[128]{};
            if (!parser.token(tokenizer.data(), token, sizeof(token))) break;
            if (token[0] == '#') {
                parser.skip_line(tokenizer.data());
                continue;
            }
            if (_stricmp(token, "FIREFX_INFO_START") == 0) {
                entries = true;
                continue;
            }
            if (_stricmp(token, "FIREFX_INFO_END") == 0) {
                ended = true;
                break;
            }
            if (!entries) continue;
            auto group = parser.group(token);
            if (group == -1) {
                parser.skip_line(tokenizer.data());
                continue;
            }
            if (group < 0 || static_cast<std::size_t>(group) >= next.groups.size())
                throw std::runtime_error("native fire material index out of range");
            auto& info = next.groups[group];
            info.flammability = number();
            info.burn_time = number();
            info.burn_strength = number();
            if (!parser.token(tokenizer.data(), token, sizeof(token)))
                throw std::runtime_error("missing fire effect name");
            info.effect = std::string_view(token) == "-" ? 0 : parser.hash(0, token);
        }
        if (!ended) throw std::runtime_error("fire settings are missing FIREFX_INFO_END");
    }
    std::memcpy(change.after.data(), &next, sizeof(next));
    return change;
}
}  // namespace sandloader::native_settings_detail

namespace sandloader {
using native_settings_detail::Construct;
NativeOwnedChange::NativeOwnedChange(void* target, std::size_t size, Construct construct, Construct destroy,
                                     std::span<const std::pair<std::size_t, std::size_t>> fields)
    : target_(target), destroy_(destroy) {
    if (!target || !construct || !destroy || (size != 56 && size != 88 && size != 952 && size != 2112) ||
        (size == 2112 && fields.empty()))
        throw std::runtime_error("unsupported native allocated settings object");
    fields_.assign(fields.begin(), fields.end());
    if (fields_.empty()) fields_.emplace_back(0, size);
    std::size_t end = 0;
    for (const auto& [offset, length] : fields_) {
        if (!length || offset < end || offset > size || length > size - offset)
            throw std::runtime_error("invalid native allocated settings field range");
        end = offset + length;
    }
    inactive_.resize(size);
    expected_.resize(size);
    std::memcpy(expected_.data(), target, size);
    try {
        construct(inactive_.data());
    } catch (...) {
        destroy_(inactive_.data());
        throw;
    }
}
NativeOwnedChange::~NativeOwnedChange() { destroy_(inactive_.data()); }
void NativeOwnedChange::swap_objects() {
    auto live = static_cast<std::uint8_t*>(target_);
    for (const auto& [offset, length] : fields_)
        if (std::memcmp(live + offset, expected_.data() + offset, length) != 0)
            throw std::runtime_error("native allocated settings changed after staging");
    for (const auto& [offset, length] : fields_)
        std::swap_ranges(live + offset, live + offset + length, inactive_.begin() + offset);
    std::memcpy(expected_.data(), live, expected_.size());
}
void NativeOwnedChange::commit() {
    if (applied_) throw std::runtime_error("native allocated settings already committed");
    swap_objects();
    applied_ = true;
}
void NativeOwnedChange::rollback() {
    if (!applied_) return;
    swap_objects();
    applied_ = false;
}
void NativeScalarChange::commit() {
    if (applied || !target || before.empty() || before.size() != after.size() ||
        (water_region && *water_region != expected_region) || std::memcmp(target, before.data(), before.size()) != 0)
        throw std::runtime_error("native settings changed after staging");
    std::memcpy(target, after.data(), after.size());
    applied = true;
}
void NativeScalarChange::rollback() {
    if (!applied) return;
    if (!target || before.empty() || before.size() != after.size() ||
        (water_region && *water_region != expected_region) || std::memcmp(target, after.data(), after.size()) != 0)
        throw std::runtime_error("native settings changed before rollback");
    std::memcpy(target, before.data(), before.size());
    applied = false;
}
}  // namespace sandloader
