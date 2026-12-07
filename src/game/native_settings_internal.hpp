// Internal declarations shared by the native settings staging translation units.
#pragma once
#include "native_array.hpp"
#include "native_settings.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <deque>
#include <format>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace sandloader::native_settings_detail {
// ---- Native parser plumbing
using Initialize = void (*)(void*, void*, void*);
using Construct = void (*)(void*);
using ParseObject = bool (*)(void*, const char*, const char*, void*, void*, bool, void*);
class MemoryFile {
    Bytes storage_;
    std::string path_;

public:
    MemoryFile(const Bytes& bytes, std::string_view extension, std::size_t limit = 1024 * 1024) {
        if (bytes.empty() || bytes.size() > limit || std::find(bytes.begin(), bytes.end(), 0) != bytes.end())
            throw std::runtime_error("native settings file is empty, oversized or contains NUL");
        // LoadTree sanitizes memory-device storage even when freeOnClose is false.
        storage_ = bytes;
        path_ = std::format("memory:${:x},{},0:SandLoader.{}", reinterpret_cast<std::uintptr_t>(storage_.data()),
                            storage_.size(), extension);
    }
    MemoryFile(const MemoryFile&) = delete;
    MemoryFile& operator=(const MemoryFile&) = delete;
    const char* c_str() const { return path_.c_str(); }
};
struct XmlParser {
    void* (*load)(void*, const char*, const char*, void*);
    Construct destroy_tree, release;
    void* (*attribute)(void*, const char*);
    void* (*child)(void*, const char*, void*, bool);
    std::uint32_t (*hash)(unsigned, const char*);
    const char* (*attribute_text)(void*, char*, int, bool);
};
class XmlTree {
    const XmlParser& parser_;
    void* tree_;
    mutable std::deque<std::string> converted_attributes_;

public:
    XmlTree(void* manager, const Bytes& bytes, const XmlParser& parser, std::size_t limit = 1024 * 1024)
        : parser_(parser) {
        MemoryFile path(bytes, "xml", limit);
        tree_ = parser.load(manager, path.c_str(), "xml", nullptr);
        if (!tree_) throw std::runtime_error("native parser rejected settings XML");
    }
    ~XmlTree() {
        parser_.destroy_tree(tree_);
        parser_.release(tree_);
    }
    XmlTree(const XmlTree&) = delete;
    XmlTree& operator=(const XmlTree&) = delete;
    void* root() const { return *static_cast<void**>(tree_); }
    void* child(void* parent, const char* name, void* previous = nullptr) const {
        return parent ? parser_.child(parent, name, previous, true) : nullptr;
    }
    const char* attribute(void* node, const char* name) const {
        auto value = node ? parser_.attribute(node, name) : nullptr;
        if (!value) return nullptr;
        if (static_cast<const std::uint8_t*>(value)[16] > 3)
            throw std::runtime_error("unsupported native XML attribute type");
        std::array<char, 384> buffer{};
        auto text = parser_.attribute_text(value, buffer.data(), static_cast<int>(buffer.size()), false);
        if (text != buffer.data()) return text;
        // Numeric/bool values use scratch storage; callers retain multiple attributes until tree destruction.
        converted_attributes_.emplace_back(text);
        return converted_attributes_.back().c_str();
    }
};
template <class T>
T time_number(const char* text) {
    if (!text) return {};
    std::string_view input = text;
    auto first = input.find_first_not_of(" \t\r\n"), last = input.find_last_not_of(" \t\r\n");
    if (first == std::string_view::npos) throw std::runtime_error("empty time setting");
    input = input.substr(first, last - first + 1);
    if (input.front() == '+') input.remove_prefix(1);
    T value{};
    auto parsed = std::from_chars(input.data(), input.data() + input.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size())
        throw std::runtime_error("invalid time setting number");
    return value;
}
struct ParticleField {
    unsigned offset, size;
    enum Kind { Float, Boolean, Integer } kind = Float;
};
template <class T>
using WeatherArray = NativeArray<T>;

// ---- native_settings_objects.cpp: fixed-layout settings objects and fireFx
void validate_settings(void* target, void* manager, void* descriptor, const Bytes& xml);
void parse_settings(void* object, void* manager, void* descriptor, const Bytes& xml, Initialize initialize,
                    ParseObject parse);
NativeScalarChange stage_scalar(void* target, std::size_t size, void* manager, void* descriptor, const Bytes& xml,
                                Construct construct, Initialize initialize, ParseObject parse);
std::unique_ptr<NativeOwnedChange> stage_owned(void* target, std::size_t size, void* manager, void* descriptor,
                                               const Bytes& xml, Construct construct, Construct destroy,
                                               ParseObject parse);
NativeScalarChange stage_player_switch(void* target, void* manager, void* descriptor, const Bytes& xml,
                                       Construct construct, Construct destroy, ParseObject parse);
struct FireParser {
    void* asset;
    void* tokenizer_vtable;
    void* (*open)(void*, const char*, const char*, bool, unsigned char);
    Construct close;
    void (*initialize)(void*, const char*, void*);
    float (*number)(void*, bool);
    unsigned (*token)(void*, char*, int);
    Construct skip_line;
    int (*group)(const char*);
    std::uint32_t (*hash)(unsigned, const char*);
};
NativeScalarChange stage_fire(void* target, std::span<const Bytes> files, const FireParser& parser);

// ---- native_settings_timecycle.cpp: timecycles, clock and timecycle modifiers
std::string_view node_text(const void* pointer, std::size_t limit);
NativeScalarChange stage_timecycle(void* target, void* manager, const Bytes& xml,
                                   std::span<const std::uint32_t> regions, std::span<const char* const> variables,
                                   const XmlParser& parser, void (*initialize)(void*, const char*));
struct ClockSample {
    std::int32_t hour, duration;
    std::uint32_t underwater;
};
struct CycleSample {
    float hour, duration;
};
static_assert(sizeof(ClockSample) == 12 && sizeof(CycleSample) == 8);
struct TimeTargets {
    std::int32_t* mode;
    std::span<ClockSample> clock;
    std::span<CycleSample> cycle;
    std::span<const std::uint32_t> regions;
    std::array<float*, 6> sky;
};
std::vector<NativeScalarChange> stage_time(const TimeTargets& targets, void* manager, const Bytes& xml,
                                           const XmlParser& parser);
std::vector<ModifierSpec> parse_modifiers(void* manager, std::span<const Bytes> files,
                                          std::span<const char* const> variables, const XmlParser& parser);

// ---- native_settings_weather.cpp: weather and weather particles
struct WeatherType;
struct WeatherFunctions {
    Construct construct, destroy;
    ParseObject parse;
    void (*type)(void*, const WeatherType*);
    std::uint32_t (*hash)(unsigned, const char*);
};
NativeScalarChange stage_particle(void* target, std::size_t size, void* manager, void* descriptor, const Bytes& current,
                                  const Bytes& next, Construct construct, ParseObject parse, std::uintptr_t vtable);
NativeScalarChange stage_weather_duration(std::uint8_t* target);
std::vector<NativeScalarChange> stage_weather(
    std::uint8_t* target, std::array<std::uint8_t*, 3> systems, void* manager, void* descriptor,
    std::span<const Bytes> current_files, std::span<const Bytes> next_files, const WeatherFunctions& functions,
    const std::function<void(std::uint8_t*, std::string_view, std::string_view, std::vector<NativeScalarChange>&)>&
        particles);

// ---- native_settings_clouds.cpp: cloud hats and cloud keyframes
struct CloudCurveFunctions {
    Construct construct, destroy;
    void (*add)(void*, const float*, const float*);
    void (*copy)(void*, void*);
};
struct CloudMapFunctions {
    Construct construct, destroy, settings_construct, settings_destroy;
    void* (*allocate)(std::size_t, std::size_t);
    void* (*insert)(void*, const std::uint32_t*, void*);
    CloudCurveFunctions curve;
};
std::unique_ptr<NativeOwnedChange> stage_cloud_hats(void* target, void* manager, void* descriptor, const Bytes& current,
                                                    const Bytes& next, Construct construct, Construct destroy,
                                                    ParseObject parse);
std::unique_ptr<NativeOwnedChange> stage_cloud_keyframes(void* target, unsigned hats, void* manager,
                                                         const Bytes& current, const Bytes& next, const XmlParser& xml,
                                                         const CloudMapFunctions& functions);
}  // namespace sandloader::native_settings_detail
