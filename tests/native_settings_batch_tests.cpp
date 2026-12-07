#include "game/native_settings_batch.cpp"
#include <array>
#include <iostream>
#include <set>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
namespace {
unsigned destroyed = 0;
std::uint8_t destroyed_value = 0;
struct Settings {
    std::vector<std::string> events;
    std::optional<std::string> stage_scalar(std::string_view path, const sandloader::Bytes&) {
        if (path.ends_with("watertune_heistisland.xml")) return {};
        return std::string(path);
    }
    std::string stage_owned(std::string_view path, const sandloader::Bytes&) { return std::string(path); }
    std::string stage_timecycle(std::size_t slot, const sandloader::Bytes&) { return "cycle" + std::to_string(slot); }
    std::string stage_fire(std::span<const sandloader::Bytes> files) {
        CHECK(files.size() == 2 && files[0] == sandloader::Bytes{'z'} && files[1] == sandloader::Bytes{'a'});
        return "fire";
    }
    std::string stage_modifiers(std::span<const sandloader::Bytes> before, std::span<const sandloader::Bytes> after) {
        CHECK(before.size() == 2 && after.size() == 2 && after[0] == sandloader::Bytes{'a'} &&
              after[1] == sandloader::Bytes{'z'});
        return "mods";
    }
    std::vector<std::string> stage_time(const sandloader::Bytes&) { return {"clock", "sky"}; }
    std::vector<std::string> stage_weather(std::span<const sandloader::Bytes> before,
                                           std::span<const sandloader::Bytes> after,
                                           const sandloader::NativeSettingsBatch::Read& read) {
        CHECK(std::equal(before.begin(), before.end(), after.begin(), after.end()));  // Particle-only override.
        auto old = read("common:/particle.xml", false), next = read("common:/particle.xml", true);
        return old == next ? std::vector<std::string>{} : std::vector<std::string>{"particle"};
    }
    std::string stage_cloud_keyframes(const sandloader::Bytes&, const sandloader::Bytes&) { return "keys"; }
    std::string stage_cloud_hats(const sandloader::Bytes&, const sandloader::Bytes&) { return "hats"; }
};
template <class F>
bool rejects(F f) {
    try {
        f();
        return false;
    } catch (...) { return true; }
}
void run() {
    Settings settings;
    sandloader::SettingsCatalog catalog{{"common:/cycle0.xml", "common:/cycle1.xml"},
                                        {"common:/mod_a.xml", "common:/mod_z.xml"},
                                        {"common:/weather.xml"},
                                        {"common:/time.xml"},
                                        {"common:/fire_z.dat", "common:/fire_a.dat"}};
    std::set<std::string> read_paths;
    sandloader::NativeSettingsBatch::Read read = [&](std::string_view path, bool next) {
        read_paths.emplace(path);
        if (!next || path == "common:/weather.xml") return sandloader::Bytes{'0'};
        if (path.find("_a.") != std::string_view::npos) return sandloader::Bytes{'a'};
        if (path.find("_z.") != std::string_view::npos) return sandloader::Bytes{'z'};
        return sandloader::Bytes{'1'};
    };
    sandloader::stage_settings_batch(settings, catalog, read,
                                     [&](std::string item) { settings.events.push_back(item); });
    CHECK(read_paths.contains("commoncrc:/data/clouds.xml"));
    CHECK(read_paths.contains("common:/data/cloudkeyframes.xml"));
    for (auto name : {"cycle0", "cycle1", "fire", "mods", "clock", "sky", "particle", "keys", "hats"})
        CHECK(std::count(settings.events.begin(), settings.events.end(), name) == 1);
    CHECK(std::count(settings.events.begin(), settings.events.end(), "common:/data/watertune_heistisland.xml") == 0);
    CHECK(settings.events.size() == 17);
    auto invalid_catalog = catalog;
    invalid_catalog.time.clear();
    CHECK(rejects([&] { sandloader::stage_settings_batch(settings, invalid_catalog, read, [](auto) {}); }));
    invalid_catalog = catalog;
    invalid_catalog.weather.clear();
    CHECK(rejects([&] { sandloader::stage_settings_batch(settings, invalid_catalog, read, [](auto) {}); }));
    {
        std::uint8_t a = 1, b = 2;
        sandloader::SettingsChanges changes;
        changes.add(sandloader::NativeScalarChange{&a, {1}, {3}});
        changes.add(sandloader::NativeScalarChange{&b, {2}, {4}});
        changes.commit();
        CHECK(a == 3 && b == 4);
        changes.commit();
        CHECK(a == 3 && b == 4);
        changes.rollback();
        CHECK(a == 1 && b == 2);
        changes.rollback();
        CHECK(a == 1 && b == 2);
        b = 9;
        CHECK(rejects([&] { changes.commit(); }) && a == 1 && b == 9);
        b = 2;
        changes.commit();
        CHECK(a == 3 && b == 4);
        a = 8;
        CHECK(rejects([&] { changes.rollback(); }) && b == 2 && a == 8);
        a = 3;
        changes.rollback();
        CHECK(a == 1 && b == 2);
    }
    {
        std::uint8_t a = 1, b = 9;
        std::array<std::uint8_t, 88> owned{};
        owned[0] = 6;
        {
            sandloader::SettingsChanges changes;
            changes.add(sandloader::NativeScalarChange{&a, {1}, {3}});
            changes.add(std::make_unique<sandloader::NativeOwnedChange>(
                owned.data(), owned.size(), [](void* p) { *static_cast<std::uint8_t*>(p) = 7; },
                [](void* p) {
                    ++destroyed;
                    destroyed_value = *static_cast<std::uint8_t*>(p);
                }));
            changes.add(sandloader::NativeScalarChange{&b, {2}, {4}});
            CHECK(rejects([&] { changes.commit(); }));
            CHECK(a == 1 && b == 9 && owned[0] == 6 && !destroyed);
            b = 2;
            changes.commit();
            CHECK(a == 3 && b == 4 && owned[0] == 7);
            changes.rollback();
            CHECK(a == 1 && b == 2 && owned[0] == 6 && !destroyed);
        }
        CHECK(destroyed == 1 && destroyed_value == 7 && owned[0] == 6);
    }
}
}  // namespace
int main() {
    try {
        run();
        std::cout << "Settings group order, particle-only changes and batch rollback tests passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
