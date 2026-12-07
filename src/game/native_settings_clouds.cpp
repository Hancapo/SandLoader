// Staging of the cloud hat catalog and the cloud keyframe map with its resampled curves.
#include "native_cloud_layout.hpp"
#include "native_settings_internal.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <type_traits>

namespace sandloader::native_settings_detail {
namespace {
struct alignas(16) CloudKey {
    std::array<float, 4> time{}, value{};
};
struct CloudCurve {
    CloudKey* keys = nullptr;
    std::uint16_t count = 0, capacity = 0;
    std::uint32_t padding = 0;
    std::uint64_t flags = 0;
    void* parser_data = nullptr;
};
static_assert(sizeof(CloudKey) == 32 && sizeof(CloudCurve) == 32);
void validate_cloud_curve(const CloudCurve& curve) {
    if (curve.count > curve.capacity || curve.count > 4096 || (curve.count && !curve.keys))
        throw std::runtime_error("invalid native cloud curve array");
    for (unsigned i = 0; i < curve.count; ++i) {
        const auto& key = curve.keys[i];
        if (!std::isfinite(key.time[0]) ||
            (i && (key.time[0] <= curve.keys[i - 1].time[0] || !std::isfinite(key.time[1]) || key.time[1] <= 0)) ||
            !std::all_of(key.value.begin(), key.value.end(), [](float v) { return std::isfinite(v); }))
            throw std::runtime_error("invalid native cloud curve key");
    }
}
void resample_cloud_curve(CloudCurve* target, const CloudCurve& source, std::span<const float> times,
                          const CloudCurveFunctions& functions) {
    const auto* curve = &source;
    if (times.empty() || times.size() > 128 || times.front() != 0)
        throw std::runtime_error("invalid cloud sample times");
    for (std::size_t i = 0; i < times.size(); ++i)
        if (!std::isfinite(times[i]) || times[i] < 0 || times[i] >= 24 || (i && times[i] <= times[i - 1]))
            throw std::runtime_error("cloud sample times are not ordered within one day");
    validate_cloud_curve(*curve);
    bool default_curve = !curve->count || (curve->count == 1 && curve->keys[0].time[0] == 0 &&
                                           std::all_of(curve->keys[0].value.begin(), curve->keys[0].value.end(),
                                                       [](float v) { return v == 0; }));
    auto query = [&](float time) {
        if (default_curve) return std::array<float, 4>{1, 1, 1, 1};
        auto value = curve->keys[curve->count - 1].value;
        for (unsigned i = 1; i < curve->count; ++i)
            if (curve->keys[i].time[0] > time) {
                const auto& left = curve->keys[i - 1];
                const auto& right = curve->keys[i];
                auto fraction = right.time[1] * (time - left.time[0]);
                for (unsigned lane = 0; lane < 4; ++lane)
                    value[lane] = (right.value[lane] - left.value[lane]) * fraction + left.value[lane];
                break;
            }
        if (!std::all_of(value.begin(), value.end(), [](float v) { return std::isfinite(v); }))
            throw std::runtime_error("cloud curve interpolation overflow");
        return value;
    };
    alignas(16) CloudCurve sampled{};
    struct Cleanup {
        void* object;
        Construct destroy;
        ~Cleanup() { destroy(object); }
    } cleanup{&sampled, functions.destroy};
    functions.construct(&sampled);
    for (auto time : times) {
        alignas(16) auto value = query(time);
        alignas(16) std::array<float, 4> t{time, time, time, time};
        functions.add(&sampled, t.data(), value.data());
    }
    alignas(16) auto midnight = query(0);
    alignas(16) std::array<float, 4> end{24, 24, 24, 24};
    functions.add(&sampled, end.data(), midnight.data());
    functions.copy(target, &sampled);
}
constexpr std::array<std::pair<std::size_t, std::size_t>, 4> cloud_manager_fields{
    {{16, 12}, {32, 4}, {40, 16}, {56, 4}}};
struct CloudHatSnapshot {
    Bytes manager;
    std::vector<std::string> names;
    std::vector<Bytes> hats;
    bool operator==(const CloudHatSnapshot&) const = default;
};
CloudHatSnapshot cloud_hat_snapshot(const void* manager) {
    CloudHatSnapshot snapshot;
    auto append = [](Bytes& bytes, const std::uint8_t* data, std::span<const ParticleField> fields) {
        for (const auto& field : fields) {
            if (field.kind == ParticleField::Float) {
                for (unsigned i = 0; i < field.size; i += 4) {
                    float value;
                    std::memcpy(&value, data + field.offset + i, 4);
                    if (!std::isfinite(value)) throw std::runtime_error("non-finite cloud hat setting");
                }
            } else if (field.kind == ParticleField::Boolean) {
                for (unsigned i = 0; i < field.size; ++i)
                    if (data[field.offset + i] > 1) throw std::runtime_error("invalid cloud hat flag");
            }
            bytes.insert(bytes.end(), data + field.offset, data + field.offset + field.size);
        }
    };
    static constexpr ParticleField manager_fields[]{{16, 12}, {32, 4}, {56, 4}};
    static constexpr ParticleField hat_fields[]{{16, 12},
                                                {32, 12},
                                                {48, 12},
                                                {144, 8},
                                                {152, 1, ParticleField::Boolean},
                                                {176, 12},
                                                {208, 12},
                                                {224, 8},
                                                {240, 8},
                                                {256, 8},
                                                {320, 3, ParticleField::Integer},
                                                {323, 3, ParticleField::Boolean},
                                                {326, 1, ParticleField::Boolean}};
    static constexpr ParticleField layer_fields[]{{8, 4, ParticleField::Integer}, {12, 44}};
    auto hats = cloud_hats(manager);
    append(snapshot.manager, static_cast<const std::uint8_t*>(manager), manager_fields);
    for (const auto& hat : hats) {
        snapshot.names.push_back(cloud_hat_name(hat));
        auto& values = snapshot.hats.emplace_back();
        append(values, hat.data(), hat_fields);
        auto layers = cloud_layers(hat);
        auto count = static_cast<std::uint16_t>(layers.size());
        auto first = reinterpret_cast<const std::uint8_t*>(&count);
        values.insert(values.end(), first, first + 2);
        for (const auto& layer : layers) append(values, layer.data(), layer_fields);
    }
    return snapshot;
}
}  // namespace
std::unique_ptr<NativeOwnedChange> stage_cloud_hats(void* target, void* manager, void* descriptor, const Bytes& current,
                                                    const Bytes& next, Construct construct, Construct destroy,
                                                    ParseObject parse) {
    validate_settings(target, manager, descriptor, current);
    validate_settings(target, manager, descriptor, next);
    if (!cloud_hats_idle(target)) throw std::runtime_error("cloud layers still have active/preloaded/render state");
    auto expected = cloud_hat_snapshot(target);
    alignas(16) std::array<std::uint8_t, 2112> baseline{};
    struct Cleanup {
        void* object;
        Construct destroy;
        ~Cleanup() { destroy(object); }
    } cleanup{baseline.data(), destroy};
    construct(baseline.data());
    parse_settings(baseline.data(), manager, descriptor, current, nullptr, parse);
    if (expected != cloud_hat_snapshot(baseline.data()))
        throw std::runtime_error("cloud hat baseline differs from resolved file");
    auto change = std::make_unique<NativeOwnedChange>(target, 2112, construct, destroy, cloud_manager_fields);
    parse_settings(change->staged_object(), manager, descriptor, next, nullptr, parse);
    auto desired = cloud_hat_snapshot(change->staged_object());
    if (expected.names != desired.names) throw std::runtime_error("cloud hat identities/order changed");
    if (!cloud_hats_idle(target) || !cloud_hats_idle(change->staged_object()))
        throw std::runtime_error("cloud layers became active during staging");
    return change;
}
namespace {
struct CloudList {
    void* vtable = nullptr;
    WeatherArray<std::int32_t> probability;
    std::uint32_t* bits = nullptr;
    std::uint16_t words = 0, bit_count = 0;
    std::uint32_t padding = 0;
};
struct CloudSettingsObject {
    void* vtable = nullptr;
    CloudList list;
    std::array<CloudCurve, 11> curves;
};
struct CloudNode {
    std::uint32_t hash = 0, padding = 0;
    CloudSettingsObject settings;
    CloudNode* next = nullptr;
};
struct CloudMap {
    void* vtable = nullptr;
    CloudNode** buckets = nullptr;
    std::uint16_t bucket_count = 0, count = 0;
    std::uint32_t flags = 0;
    WeatherArray<float> times;
    WeatherArray<std::uint8_t> parsed;
};
static_assert(sizeof(CloudList) == 40 && sizeof(CloudSettingsObject) == 400 && sizeof(CloudNode) == 416 &&
              sizeof(CloudMap) == 56);
constexpr const char* cloud_curves[]{"CloudColor",
                                     "CloudLightColor",
                                     "CloudAmbientColor",
                                     "CloudSkyColor",
                                     "CloudBounceColor",
                                     "CloudEastColor",
                                     "CloudWestColor",
                                     "CloudScaleFillColors",
                                     "CloudDensityShift_Scale_ScatteringConst_Scale",
                                     "CloudPiercingLightPower_Strength_NormalStrength_Thickness",
                                     "CloudScaleDiffuseFillAmbient_WrapAmount"};
template <class T>
std::vector<T> cloud_numbers(const XmlTree& tree, void* node, std::size_t text_limit, std::size_t count_limit) {
    if (!node) throw std::runtime_error("missing cloud numeric array");
    if (auto content = tree.attribute(node, "content")) {
        const auto expected = std::is_floating_point_v<T> ? "float_array" : "int_array";
        if (std::string_view(content) != expected) throw std::runtime_error("unexpected cloud array encoding");
        auto raw = static_cast<const std::uint8_t*>(node);
        auto data = *reinterpret_cast<const std::uint8_t* const*>(raw + 64);
        auto length = *reinterpret_cast<const std::uint32_t*>(raw + 72);
        auto capacity = *reinterpret_cast<const std::uint32_t*>(raw + 76);
        if (length % 4 || length / 4 > count_limit || length > capacity || (length && !data))
            throw std::runtime_error("invalid native cloud array bounds");
        // The XML parser has already decoded content-tagged arrays into four-byte words.
        using Word = std::conditional_t<std::is_floating_point_v<T>, float, std::int32_t>;
        std::vector<T> values(length / 4);
        for (std::size_t i = 0; i < values.size(); ++i) {
            Word value;
            std::memcpy(&value, data + 4 * i, 4);
            if (!std::isfinite(static_cast<double>(value))) throw std::runtime_error("non-finite cloud numeric array");
            values[i] = static_cast<T>(value);
        }
        return values;
    }
    auto text = node_text(node, text_limit);
    std::vector<T> values;
    while (true) {
        auto begin = text.find_first_not_of(" \t\r\n,");
        if (begin == std::string_view::npos) return values;
        text.remove_prefix(begin);
        auto end = text.find_first_of(" \t\r\n,");
        auto token = text.substr(0, end);
        if (token.front() == '+') token.remove_prefix(1);
        T value{};
        std::from_chars_result parsed;
        if constexpr (std::is_integral_v<T>) {
            bool hex = token.starts_with("0x") || token.starts_with("0X");
            if (hex) token.remove_prefix(2);
            parsed = std::from_chars(token.data(), token.data() + token.size(), value, hex ? 16 : 10);
        } else
            parsed = std::from_chars(token.data(), token.data() + token.size(), value);
        if (parsed.ec != std::errc{} || parsed.ptr != token.data() + token.size() || values.size() == count_limit ||
            (std::is_floating_point_v<T> && !std::isfinite(static_cast<double>(value))))
            throw std::runtime_error("invalid cloud numeric array");
        values.push_back(value);
        if (end == std::string_view::npos) return values;
        text.remove_prefix(end);
    }
}
struct CloudMapSnapshot {
    std::vector<float> times;
    std::map<std::uint32_t, Bytes> entries;
    bool operator==(const CloudMapSnapshot&) const = default;
};
CloudMapSnapshot cloud_snapshot(const CloudMap& map, unsigned hats) {
    CloudMapSnapshot result;
    auto times = map.times.values(128);
    result.times.assign(times.begin(), times.end());
    if (times.empty() || times.front() != 0 || map.bucket_count > 4096 || map.count > 1024 ||
        (map.bucket_count && !map.buckets) || map.parsed.count)
        throw std::runtime_error("invalid native cloud map");
    for (std::size_t i = 0; i < times.size(); ++i)
        if (!std::isfinite(times[i]) || times[i] >= 24 || (i && times[i] <= times[i - 1]))
            throw std::runtime_error("invalid native cloud times");
    for (unsigned bucket = 0; bucket < map.bucket_count; ++bucket)
        for (auto node = map.buckets[bucket]; node; node = node->next) {
            if (result.entries.size() >= map.count || result.entries.contains(node->hash))
                throw std::runtime_error("invalid cloud map chain");
            auto& bytes = result.entries[node->hash];
            auto append = [&](const void* pointer, std::size_t size) {
                auto first = static_cast<const std::uint8_t*>(pointer);
                bytes.insert(bytes.end(), first, first + size);
            };
            const auto& list = node->settings.list;
            auto probability = list.probability.values(2048);
            if (probability.size() != hats + 1 || list.bit_count != hats + 1 || list.words != (hats + 32) / 32 ||
                !list.bits)
                throw std::runtime_error("cloud list differs from the current hat catalog");
            append(probability.data(), probability.size_bytes());
            append(list.bits, 4 * list.words);
            for (const auto& curve : node->settings.curves) {
                validate_cloud_curve(curve);
                append(&curve.count, 2);
                for (unsigned i = 0; i < curve.count; ++i) {
                    append(&curve.keys[i].time[0], 4);
                    append(curve.keys[i].value.data(), 16);
                }
            }
        }
    if (result.entries.size() != map.count) throw std::runtime_error("cloud map count differs from its chains");
    return result;
}
void populate_cloud_map(CloudMap& map, unsigned hats, void* manager, const Bytes& file, const XmlParser& xml,
                        const CloudMapFunctions& functions) {
    if (hats >= 2048) throw std::runtime_error("unsupported cloud hat count");
    XmlTree tree(manager, file, xml);
    auto times = cloud_numbers<float>(tree, tree.child(tree.root(), "KeyframeTimes"), file.size(), 128);
    if (times.empty() || times.front() != 0) throw std::runtime_error("cloud keyframes must start at midnight");
    for (std::size_t i = 0; i < times.size(); ++i)
        if (times[i] >= 24 || (i && times[i] <= times[i - 1]))
            throw std::runtime_error("cloud times are not ordered within one day");
    map.times.data = static_cast<float*>(functions.allocate(times.size() * 4, 4));
    if (!map.times.data) throw std::bad_alloc();
    map.times.count = map.times.capacity = static_cast<std::uint16_t>(times.size());
    std::copy(times.begin(), times.end(), map.times.data);
    auto items = tree.child(tree.root(), "SettingsMap");
    std::vector<std::uint32_t> names;
    for (auto item = tree.child(items, "Item"); item; item = tree.child(items, "Item", item)) {
        auto name_node = tree.child(item, "Name"), settings = tree.child(item, "Settings");
        if (!name_node || !settings || names.size() == 1024) throw std::runtime_error("invalid cloud settings entry");
        auto text = node_text(name_node, 255);
        if (text.empty()) throw std::runtime_error("empty cloud settings name");
        auto hash = xml.hash(0, std::string(text).c_str());
        if (std::find(names.begin(), names.end(), hash) != names.end())
            continue;  // Native PostLoad keeps the first duplicate.
        names.push_back(hash);
        alignas(16) CloudSettingsObject object{};
        struct Cleanup {
            void* object;
            Construct destroy;
            ~Cleanup() { destroy(object); }
        } cleanup{&object, functions.settings_destroy};
        functions.settings_construct(&object);
        auto list_node = tree.child(settings, "CloudList");
        auto probabilities =
            cloud_numbers<std::int64_t>(tree, tree.child(list_node, "mProbability"), file.size(), 2048);
        auto bits_node = tree.child(list_node, "mBits");
        auto bits = cloud_numbers<std::int64_t>(tree, bits_node, file.size(), 64);
        if (probabilities.size() != hats + 1 || time_number<unsigned>(tree.attribute(bits_node, "bits")) != hats + 1 ||
            bits.size() != (hats + 32) / 32 || object.list.probability.count != hats + 1 ||
            object.list.probability.capacity < hats + 1 || !object.list.probability.data ||
            object.list.bit_count != hats + 1 || object.list.words != bits.size() || !object.list.bits)
            throw std::runtime_error("cloud probabilities/bitset differ from the hat catalog");
        std::int64_t sum = 0;
        for (std::size_t i = 0; i < probabilities.size(); ++i) {
            auto probability = probabilities[i];
            if (probability < 0 || probability > 0x7fffffff || sum > 0x7fffffff - probability)
                throw std::runtime_error("invalid cloud selection probability");
            sum += probability;
            object.list.probability.data[i] = static_cast<std::int32_t>(probability);
        }
        for (std::size_t i = 0; i < bits.size(); ++i) {
            if (bits[i] < INT32_MIN || bits[i] > UINT32_MAX) throw std::runtime_error("invalid cloud bitset word");
            object.list.bits[i] = static_cast<std::uint32_t>(bits[i]);
        }
        auto remainder = (hats + 1) % 32;
        if (remainder && (object.list.bits[bits.size() - 1] >> remainder))
            throw std::runtime_error("cloud bitset selects a nonexistent hat");
        for (std::size_t i = 0; i < object.curves.size(); ++i) {
            auto node = tree.child(settings, cloud_curves[i]);
            std::vector<CloudKey> keys;
            if (node) {
                auto data = tree.child(node, "keyData");
                auto count_node = tree.child(data, "numKeyEntries");
                if (!count_node || !tree.attribute(count_node, "value"))
                    throw std::runtime_error("cloud curve has no key count");
                auto count = time_number<unsigned>(tree.attribute(count_node, "value"));
                if (count > 4096) throw std::runtime_error("cloud curve has too many keys");
                if (count) {
                    auto values = cloud_numbers<float>(tree, tree.child(data, "keyEntryData"), file.size(), 4096 * 5);
                    if (values.size() != 5 * count) throw std::runtime_error("cloud curve count differs from its data");
                    keys.resize(count);
                    for (unsigned j = 0; j < count; ++j) {
                        keys[j].time[0] = values[5 * j];
                        std::copy_n(values.data() + 5 * j + 1, 4, keys[j].value.begin());
                        if (j) keys[j].time[1] = 1.0f / (keys[j].time[0] - keys[j - 1].time[0]);
                    }
                }
            }
            CloudCurve source{keys.data(), static_cast<std::uint16_t>(keys.size()),
                              static_cast<std::uint16_t>(keys.size())};
            resample_cloud_curve(&object.curves[i], source, times, functions.curve);
        }
        functions.insert(&map.buckets, &hash, &object);
    }
    if (names.empty()) throw std::runtime_error("cloud keyframe map is empty");
    cloud_snapshot(map, hats);
}
}  // namespace
std::unique_ptr<NativeOwnedChange> stage_cloud_keyframes(void* target, unsigned hats, void* manager,
                                                         const Bytes& current, const Bytes& next, const XmlParser& xml,
                                                         const CloudMapFunctions& functions) {
    auto& live = *static_cast<const CloudMap*>(target);
    CloudMap baseline{};
    struct Cleanup {
        void* object;
        Construct destroy;
        ~Cleanup() { destroy(object); }
    } cleanup{&baseline, functions.destroy};
    functions.construct(&baseline);
    populate_cloud_map(baseline, hats, manager, current, xml, functions);
    if (cloud_snapshot(live, hats) != cloud_snapshot(baseline, hats))
        throw std::runtime_error("cloud keyframe baseline differs from resolved file");
    auto change = std::make_unique<NativeOwnedChange>(target, sizeof(CloudMap), functions.construct, functions.destroy);
    populate_cloud_map(*static_cast<CloudMap*>(change->staged_object()), hats, manager, next, xml, functions);
    return change;
}
}  // namespace sandloader::native_settings_detail
