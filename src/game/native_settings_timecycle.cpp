// XML-tree staging of timecycles, the clock (time samples and sky angles) and timecycle modifiers.
#include "native_settings_internal.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>

namespace sandloader::native_settings_detail {
std::string_view node_text(const void* pointer, std::size_t limit) {
    auto node = static_cast<const std::uint8_t*>(pointer);
    auto data = *reinterpret_cast<const char* const*>(node + 64);
    auto length = *reinterpret_cast<const std::uint32_t*>(node + 72);
    auto end = data && length && length <= limit + 1 ? static_cast<const char*>(std::memchr(data, 0, length)) : nullptr;
    if (!end) throw std::runtime_error("native XML variable has no terminated value text");
    return {data, static_cast<std::size_t>(end - data)};
}
NativeScalarChange stage_timecycle(void* target, void* manager, const Bytes& xml,
                                   std::span<const std::uint32_t> regions, std::span<const char* const> variables,
                                   const XmlParser& parser, void (*initialize)(void*, const char*)) {
    validate_settings(target, manager, target, xml);
    if (regions.empty() || regions.size() > 2) throw std::runtime_error("unsupported timecycle region count");
    std::uint32_t name_hash = 0;
    {
        XmlTree tree(manager, xml, parser);
        auto cycle = tree.child(tree.root(), "cycle");
        auto name_text = tree.attribute(cycle, "name"), count_text = tree.attribute(cycle, "regions");
        if (!name_text || !*name_text || !count_text)
            throw std::runtime_error("timecycle requires cycle name and region count");
        unsigned parsed_count = 0;
        auto end = count_text + std::strlen(count_text);
        auto parsed = std::from_chars(count_text, end, parsed_count);
        if (parsed.ec != std::errc{} || parsed.ptr != end || parsed_count != regions.size())
            throw std::runtime_error("timecycle region topology differs from the active map");
        void* region = nullptr;
        for (auto hash : regions) {
            region = tree.child(cycle, "region", region);
            if (!region) throw std::runtime_error("timecycle region is missing");
            auto region_name = tree.attribute(region, "name");
            if (!region_name || !*region_name || parser.hash(0, region_name) != hash)
                throw std::runtime_error("timecycle region identity/order differs from the active map");
            for (auto variable : variables) {
                auto node = static_cast<const std::uint8_t*>(tree.child(region, variable));
                if (!node) continue;
                // Retail uses strtok: a null first argument resumes an unrelated token stream.
                node_text(node, xml.size());
            }
        }
        if (tree.child(cycle, "region", region)) throw std::runtime_error("timecycle has extra regions");
        name_hash = parser.hash(0, name_text);
    }
    auto name = static_cast<std::uint8_t*>(target) + 22464;
    std::uint32_t current_hash;
    std::memcpy(&current_hash, name, 4);
    if (current_hash != name_hash) throw std::runtime_error("timecycle identity differs from the active slot");
    NativeScalarChange change{target, Bytes(22496), Bytes(22496)};
    std::memcpy(change.before.data(), target, change.before.size());
    change.after = change.before;
    // Init fills defaults before loading; a complemented hash detects its otherwise silent load failure.
    auto marker = ~name_hash;
    std::memcpy(change.after.data() + 22464, &marker, 4);
    MemoryFile path(xml, "xml");
    initialize(change.after.data(), path.c_str());
    std::memcpy(&marker, change.after.data() + 22464, 4);
    if (marker != name_hash)
        throw std::runtime_error(std::format(
            "native timecycle initialization did not load the staged cycle (expected={:08x}, actual={:08x}, bytes={})",
            name_hash, marker, xml.size()));
    return change;
}
std::vector<ModifierSpec> parse_modifiers(void* manager, std::span<const Bytes> files,
                                          std::span<const char* const> variables, const XmlParser& parser) {
    if (!manager || variables.empty() || variables.size() > 429)
        throw std::runtime_error("native modifier parser is not ready");
    std::vector<ModifierSpec> result;
    for (const auto& file : files) {
        XmlTree tree(manager, file, parser, 16 * 1024 * 1024);
        if (!tree.root()) throw std::runtime_error("modifier XML has no root");
        for (auto node = tree.child(tree.root(), "modifier"); node; node = tree.child(tree.root(), "modifier", node)) {
            auto name = tree.attribute(node, "name");
            if (!name || !*name || result.size() == 65535)
                throw std::runtime_error("missing modifier name or excessive catalog size");
            ModifierSpec spec{parser.hash(0, name),
                              static_cast<std::uint32_t>(time_number<std::int32_t>(tree.attribute(node, "userFlags"))),
                              {}};
            for (std::size_t i = 0; i < variables.size(); ++i) {
                auto value = tree.child(node, variables[i]);
                if (!value) continue;
                auto text = node_text(value, file.size());
                auto number = [&] {
                    auto first = text.find_first_not_of(" \t\r\n");
                    if (first == std::string_view::npos)
                        throw std::runtime_error("modifier requires two numeric values");
                    text.remove_prefix(first);
                    if (text.front() == '+') text.remove_prefix(1);
                    float parsed_value{};
                    auto parsed = std::from_chars(text.data(), text.data() + text.size(), parsed_value);
                    if (parsed.ec != std::errc{} || !std::isfinite(parsed_value))
                        throw std::runtime_error("invalid modifier value");
                    text.remove_prefix(parsed.ptr - text.data());
                    return parsed_value;
                };
                auto a = number(), b = number();
                spec.values.push_back({static_cast<std::uint32_t>(i), a, b});
            }
            result.push_back(std::move(spec));
        }
    }
    return result;
}
std::vector<NativeScalarChange> stage_time(const TimeTargets& targets, void* manager, const Bytes& xml,
                                           const XmlParser& parser) {
    if (!manager || !targets.mode || targets.clock.empty() || targets.clock.size() > 13 ||
        targets.cycle.size() != targets.clock.size() || targets.regions.empty() || targets.regions.size() > 2 ||
        std::any_of(targets.sky.begin(), targets.sky.end(), [](auto p) { return p == nullptr; }))
        throw std::runtime_error("unsupported native time settings layout");
    XmlTree tree(manager, xml, parser);
    auto root = tree.root();
    if (!root) throw std::runtime_error("time settings have no root");
    auto mode_text = tree.attribute(root, "mode");
    std::int32_t mode = mode_text && std::string_view(mode_text) == "fixed" ? 1 : 0;
    if (mode_text && std::string_view(mode_text) != "fixed" && std::string_view(mode_text) != "dynamic")
        throw std::runtime_error("unsupported clock mode");
    std::array<float, 6> sky{};
    const char* attributes[]{"sun_roll",         "sun_yaw",         "moon_roll",
                             "moon_wobble_freq", "moon_wobble_amp", "moon_wobble_offset"};
    for (std::size_t i = 0; i < sky.size(); ++i) {
        auto node = tree.child(root, i < 2 ? "suninfo" : "mooninfo");
        sky[i] = static_cast<float>(time_number<double>(tree.attribute(node, attributes[i])));
        if (i < 3) sky[i] *= 0.017453292f;  // Exact Enhanced float constant (3c8efa35).
        if (!std::isfinite(sky[i])) throw std::runtime_error("non-finite time setting");
    }
    std::vector<ClockSample> clock;
    std::vector<CycleSample> cycle;
    for (auto node = tree.child(root, "sample"); node; node = tree.child(root, "sample", node)) {
        if (clock.size() == targets.clock.size())
            throw std::runtime_error("time sample count differs from the active map");
        ClockSample sample{time_number<std::int32_t>(tree.attribute(node, "hour")),
                           time_number<std::int32_t>(tree.attribute(node, "duration")), 0};
        auto modifier = tree.attribute(node, "uw_tc_mod");
        if (modifier) sample.underwater = parser.hash(0, modifier);
        if (sample.hour < 0 || sample.hour >= 24 || sample.duration < 0 || sample.duration > 24 ||
            (!clock.empty() && sample.hour <= clock.back().hour))
            throw std::runtime_error("invalid time sample interval");
        clock.push_back(sample);
        cycle.push_back({static_cast<float>(sample.hour), static_cast<float>(sample.duration)});
    }
    if (clock.size() != targets.clock.size()) throw std::runtime_error("time sample count differs from the active map");
    std::vector<std::uint32_t> regions{parser.hash(0, "GLOBAL")};
    for (auto node = tree.child(root, "region"); node; node = tree.child(root, "region", node)) {
        auto name = tree.attribute(node, "name");
        if (!name) continue;
        if (regions.size() == targets.regions.size())
            throw std::runtime_error("time region count differs from the active map");
        regions.push_back(parser.hash(0, name));
    }
    if (!std::equal(regions.begin(), regions.end(), targets.regions.begin(), targets.regions.end()))
        throw std::runtime_error("time region identity/order differs from the active map");
    std::vector<NativeScalarChange> changes;
    auto append = [&](void* target, const void* value, std::size_t size) {
        NativeScalarChange change{target, Bytes(size), Bytes(size)};
        std::memcpy(change.before.data(), target, size);
        std::memcpy(change.after.data(), value, size);
        changes.push_back(std::move(change));
    };
    append(targets.mode, &mode, sizeof(mode));
    append(targets.clock.data(), clock.data(), clock.size() * sizeof(ClockSample));
    // The renderer owns a separate float copy; changing CClock alone leaves interpolation stale.
    append(targets.cycle.data(), cycle.data(), cycle.size() * sizeof(CycleSample));
    for (std::size_t i = 0; i < sky.size(); ++i) append(targets.sky[i], &sky[i], sizeof(float));
    return changes;
}
}  // namespace sandloader::native_settings_detail
