// Staging of weather types, cycles, GPU weather systems and their particle settings.
#include "native_settings_internal.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>

namespace sandloader::native_settings_detail {
namespace {
std::span<const ParticleField> particle_fields(std::size_t size) {
    static constexpr ParticleField emitter[]{{16, 12}, {32, 12}, {48, 8},
                                             {64, 12}, {80, 12}, {96, 1, ParticleField::Boolean}};
    static constexpr ParticleField render[]{
        {32, 16},  {48, 16},  {64, 16}, {80, 16}, {96, 8},  {104, 8}, {112, 16}, {128, 8},
        {144, 12}, {160, 12}, {176, 4}, {188, 4}, {192, 4}, {196, 4}, {200, 4},  {204, 4, ParticleField::Integer},
        {208, 4},  {216, 4}};
    if (size == 112) return emitter;
    if (size == 224) return render;
    throw std::runtime_error("unsupported native weather particle layout");
}
}  // namespace
NativeScalarChange stage_particle(void* target, std::size_t size, void* manager, void* descriptor, const Bytes& current,
                                  const Bytes& next, Construct construct, ParseObject parse, std::uintptr_t vtable) {
    auto fields = particle_fields(size);
    validate_settings(target, manager, descriptor, current);
    validate_settings(target, manager, descriptor, next);
    if (*static_cast<const std::uintptr_t*>(target) != vtable)
        throw std::runtime_error("native weather particle type differs");
    NativeScalarChange change{target, Bytes(size), Bytes(size)};
    std::memcpy(change.before.data(), target, size);
    change.after = change.before;
    auto parsed = [&](const Bytes& xml) {
        Bytes scratch(size);
        construct(scratch.data());
        parse_settings(scratch.data(), manager, descriptor, xml, nullptr, parse);
        if (*reinterpret_cast<const std::uintptr_t*>(scratch.data()) != vtable)
            throw std::runtime_error("native weather particle constructor type differs");
        // Verified member descriptors contain only scalars/vectors: no parser-owned allocations.
        for (const auto& field : fields) {
            if (field.kind == ParticleField::Float) {
                for (unsigned offset = 0; offset < field.size; offset += 4) {
                    float value;
                    std::memcpy(&value, scratch.data() + field.offset + offset, 4);
                    if (!std::isfinite(value)) throw std::runtime_error("non-finite weather particle setting");
                }
            } else if (field.kind == ParticleField::Boolean && scratch[field.offset] > 1)
                throw std::runtime_error("invalid weather particle flag");
        }
        return scratch;
    };
    auto baseline = parsed(current);
    for (const auto& field : fields)
        if (std::memcmp(baseline.data() + field.offset, change.before.data() + field.offset, field.size))
            throw std::runtime_error("weather particle baseline differs from resolved file");
    auto desired = parsed(next);
    // Preserve borrowed textures, nonserialized state, and native vector padding.
    for (const auto& field : fields)
        std::memcpy(change.after.data() + field.offset, desired.data() + field.offset, field.size);
    return change;
}
struct WeatherString {
    const char* data = nullptr;
    std::uint16_t count = 0, capacity = 0;
    std::uint32_t padding = 0;
    std::string text(std::size_t limit = 255) const {
        if (!count) return {};
        auto end = data && count <= limit && capacity > count
                       ? static_cast<const char*>(std::memchr(data, 0, count + 1))
                       : nullptr;
        if (!end || end != data + count) throw std::runtime_error("invalid native weather string");
        return {data, end};
    }
};
struct WeatherGpu {
    WeatherString name;
    std::uint32_t system = 0, padding = 0;
    WeatherString diffuse, distortion, splash;
    std::uint32_t drive = 0;
    float wind = 0, gravity = 0;
    std::uint32_t padding2 = 0;
    WeatherString emitter, render;
};
struct WeatherType {
    WeatherString name;
    std::array<float, 8> first{};
    std::uint8_t lightning = 0, sandstorm = 0;
    std::uint16_t padding = 0;
    std::array<float, 19> water{};
    WeatherString drop, mist, ground, timecycle;
    std::uint32_t cloud = 0, padding2 = 0;
};
struct WeatherCycle {
    WeatherString name;
    std::uint32_t duration = 0, padding = 0;
};
struct WeatherDocument {
    float version = 0;
    std::uint32_t padding = 0;
    WeatherArray<WeatherGpu> gpu;
    WeatherArray<WeatherType> types;
    WeatherArray<WeatherCycle> cycles;
};
struct WeatherGpuHeader {
    std::uint32_t hash, drive;
    float wind, gravity;
};
static_assert(sizeof(WeatherString) == 16 && sizeof(WeatherGpu) == 120 && sizeof(WeatherType) == 200 &&
              offsetof(WeatherType, timecycle) == 176 && sizeof(WeatherCycle) == 24 && sizeof(WeatherDocument) == 56 &&
              sizeof(WeatherGpuHeader) == 16);
namespace {
unsigned weather_cycle_total(std::span<const std::uint8_t> multipliers, unsigned duration) {
    std::uint64_t sum = 0;
    for (auto value : multipliers) sum += value;
    auto total = sum * duration;
    if (total > 0x7fffffff) throw std::runtime_error("weather cycle duration overflows native time");
    return static_cast<unsigned>(total);
}
}  // namespace
NativeScalarChange stage_weather_duration(std::uint8_t* target) {
    auto count = *reinterpret_cast<const unsigned*>(target + 6276);
    if (!count || count > 256) throw std::runtime_error("unsupported live weather dimensions");
    auto duration = *reinterpret_cast<const unsigned*>(target + 6792);
    auto total = weather_cycle_total({target + 6536, count}, duration);
    NativeScalarChange change{target + 6816, Bytes(target + 6816, target + 6820), Bytes(4)};
    std::memcpy(change.after.data(), &total, 4);
    return change;
}
std::vector<NativeScalarChange> stage_weather(
    std::uint8_t* target, std::array<std::uint8_t*, 3> systems, void* manager, void* descriptor,
    std::span<const Bytes> current_files, std::span<const Bytes> next_files, const WeatherFunctions& functions,
    const std::function<void(std::uint8_t*, std::string_view, std::string_view, std::vector<NativeScalarChange>&)>&
        particles) {
    if (!target || !manager || !descriptor || current_files.empty() || next_files.empty())
        throw std::runtime_error("native weather settings are not initialized");
    auto type_count = *reinterpret_cast<const unsigned*>(target);
    auto cycle_count = *reinterpret_cast<const unsigned*>(target + 6276);
    if (!type_count || type_count > 32 || !cycle_count || cycle_count > 256)
        throw std::runtime_error("unsupported live weather dimensions");
    auto capture = [](void* location, std::size_t size) {
        auto first = static_cast<const std::uint8_t*>(location);
        return NativeScalarChange{location, Bytes(first, first + size), Bytes(first, first + size)};
    };
    std::vector<NativeScalarChange> changes;
    // Cycle duration can be changed by visualsettings; reject a stale batch before any write.
    changes.push_back(capture(target + 6792, 4));
    auto table = capture(target, 6792), total = capture(target + 6816, 4);
    std::array<unsigned, 3> counts{};
    for (std::size_t i = 0; i < systems.size(); ++i) {
        if (!systems[i] || (counts[i] = *reinterpret_cast<const unsigned*>(systems[i])) > 12)
            throw std::runtime_error("unsupported live weather GPU dimensions");
        changes.push_back(capture(systems[i], 4));
    }
    using Identity = std::array<std::string, 7>;
    std::array<std::vector<Identity>, 3> identities;
    std::vector<Identity> type_identities;
    auto replay = [&](std::span<const Bytes> files, bool next) {
        Bytes output = table.before;
        auto& types = *reinterpret_cast<unsigned*>(output.data());
        types = 0;
        auto& cycles = *reinterpret_cast<unsigned*>(output.data() + 6276);
        cycles = 0;
        std::array<unsigned, 3> used{};
        for (const auto& file : files) {
            MemoryFile path(file, "xml");
            WeatherDocument document{};
            functions.construct(&document);
            struct Cleanup {
                WeatherDocument* object;
                Construct destroy;
                ~Cleanup() { destroy(object); }
            } cleanup{&document, functions.destroy};
            // AC5050 deep-copies these options before parsing; the borrowed array stays owned by the manager.
            alignas(8) std::array<std::uint8_t, 24> options{};
            std::memcpy(options.data(), static_cast<const std::uint8_t*>(manager) + 80, options.size());
            *reinterpret_cast<std::uint32_t*>(options.data() + 4) |= 0x02000000;
            if (!functions.parse(manager, path.c_str(), "", descriptor, &document, true, options.data()))
                throw std::runtime_error("native parser rejected weather XML");
            for (const auto& gpu : document.gpu.values(36)) {
                if (gpu.system >= 3 || used[gpu.system] >= counts[gpu.system] || gpu.drive > 4 ||
                    !std::isfinite(gpu.wind) || !std::isfinite(gpu.gravity))
                    throw std::runtime_error("weather GPU topology or values are incompatible");
                auto slot = used[gpu.system]++;
                Identity identity{gpu.name.text(),    gpu.diffuse.text(), gpu.distortion.text(),     gpu.splash.text(),
                                  gpu.emitter.text(), gpu.render.text(),  std::to_string(gpu.system)};
                if (identity[0].empty()) throw std::runtime_error("weather GPU name is empty");
                auto change = capture(systems[gpu.system] + 48 + 352 * slot, sizeof(WeatherGpuHeader));
                WeatherGpuHeader header{functions.hash(0, identity[0].c_str()), gpu.drive, gpu.wind, gpu.gravity};
                if (!next) {
                    if (std::memcmp(change.before.data(), &header, sizeof(header)))
                        throw std::runtime_error("weather GPU baseline differs from resolved files");
                    identities[gpu.system].push_back(std::move(identity));
                } else {
                    // Texture and child-path changes need their own resource transaction; VisualV retains these identities.
                    if (slot >= identities[gpu.system].size() || identity != identities[gpu.system][slot])
                        throw std::runtime_error("weather GPU resources changed identity");
                    std::memcpy(change.after.data(), &header, sizeof(header));
                    changes.push_back(std::move(change));
                    particles(systems[gpu.system] + 48 + 352 * slot, identity[4], identity[5], changes);
                }
            }
            for (const auto& type : document.types.values(32)) {
                if (types >= type_count ||
                    !std::all_of(type.first.begin(), type.first.end(), [](float v) { return std::isfinite(v); }) ||
                    !std::all_of(type.water.begin(), type.water.end(), [](float v) { return std::isfinite(v); }))
                    throw std::runtime_error("weather type topology or values are incompatible");
                type.drop.text();
                type.mist.text();
                type.ground.text();
                Identity identity{type.name.text(), normalize_hook_path(type.timecycle.text(63))};
                if (identity[0].empty()) throw std::runtime_error("weather type name is empty");
                if (!next)
                    type_identities.push_back(identity);
                else if (types >= type_identities.size() || identity != type_identities[types])
                    throw std::runtime_error("weather type resources changed identity");
                // The native function resolves particle indices against the unchanged live GPU slots.
                functions.type(output.data(), &type);
            }
            for (const auto& cycle : document.cycles.values(256)) {
                if (cycles >= cycle_count || cycle.duration > 255)
                    throw std::runtime_error("weather cycle topology or duration is incompatible");
                auto name = cycle.name.text();
                auto hash = functions.hash(0, name.c_str());
                std::uint8_t index = 0;
                for (unsigned i = 0; i < types; ++i)
                    if (*reinterpret_cast<const unsigned*>(output.data() + 4 + 196 * i) == hash) {
                        index = static_cast<std::uint8_t>(i);
                        break;
                    }
                output[6280 + cycles] = index;
                output[6536 + cycles] = static_cast<std::uint8_t>(cycle.duration ? cycle.duration : 1);
                ++cycles;
            }
        }
        if (types != type_count || cycles != cycle_count || used != counts)
            throw std::runtime_error("weather slot counts changed");
        if (!next && output != table.before) throw std::runtime_error("weather baseline differs from resolved files");
        return output;
    };
    replay(current_files, false);
    table.after = replay(next_files, true);
    auto duration = *reinterpret_cast<const unsigned*>(changes.front().before.data());
    auto value = weather_cycle_total({table.after.data() + 6536, cycle_count}, duration);
    std::memcpy(total.after.data(), &value, 4);
    changes.push_back(std::move(table));
    changes.push_back(std::move(total));
    return changes;
}
}  // namespace sandloader::native_settings_detail
