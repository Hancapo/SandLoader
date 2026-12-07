#include "runtime/live_visual.cpp"
#include "fixtures.hpp"
#include "sandloader/crypto.hpp"
#include "sandloader/layout.hpp"
#include <cstdlib>
#include <iostream>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
using namespace sandloader::live_visual;
namespace {
unsigned safe_calls = 0, reloads = 0, allocations = 0, notifications = 0;
void* alloc(std::size_t bytes, std::size_t) {
    ++allocations;
    return std::malloc(bytes);
}
void free_table(void* ptr) {
    if (ptr) {
        --allocations;
        std::free(ptr);
    }
}
bool fake_parse(void*, const char* line, Value* out) {
    std::string text = line;
    auto split = text.find(' ');
    out->hash = 0;
    for (auto c : text.substr(0, split)) out->hash = out->hash * 31 + static_cast<unsigned char>(c);
    out->value = std::strtof(line + split + 1, nullptr);
    return true;
}
void safe(void*) { ++safe_calls; }
void sort(Value* begin, Value* end, std::int64_t ideal) {
    CHECK(end - begin == ideal);
    std::stable_sort(begin, end, [](const auto& a, const auto& b) { return a.hash < b.hash; });
}
bool load(Table*, const char*) { return false; }
bool do_reload() {
    ++reloads;
    return load_hook(table, "commoncrc:/data/visualsettings.dat");
}
sandloader::Bytes content(std::string_view text) { return {text.begin(), text.end()}; }
// Model of the game's own loader: Load 0x1C2D9F0 reads lines with ReadLine 0x4F84E0 (a CR becomes NUL and ends the
// line; bytes below 0x20 and commas become spaces; leading spaces skipped), skips lines starting with NUL, space or '/',
// and ParseLine 0x1C2DCD0 rejects '#'/',' lines and lines without a space. Then the native sort.
std::vector<Value> native_load(const sandloader::Bytes& bytes) {
    std::string text(bytes.begin(), bytes.end());
    std::vector<Value> values;
    for (std::size_t start = 0; start < text.size();) {
        auto end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        auto line = text.substr(start, end - start);
        start = end + 1;
        line = line.substr(0, line.find('\r'));
        for (auto& ch : line)
            if (static_cast<unsigned char>(ch) < 0x20 || ch == ',') ch = ' ';
        line.erase(0, std::min(line.size(), line.find_first_not_of(' ')));
        if (line.empty() || line.front() == '/' || line.front() == '#' || line.find(' ') == std::string::npos) continue;
        Value value{};
        fake_parse(nullptr, line.c_str(), &value);
        values.push_back(value);
    }
    sort(values.data(), values.data() + values.size(), values.size());
    return values;
}
using Candidates = std::vector<std::string>;
// A VisualV-like package disabled and enabled at startup over update.rpf + update2.rpf + common.rpf fixtures: the
// startup table GTA loads from the mounted file validates, in either update/update2 mount order.
void mounted_baseline() {
    namespace fs = sandloader::fs;
    auto root = fs::temp_directory_path() / ("sandloader-visual-mounts-" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(root, ec);
    write_test_crypto(root);
    // Stock update.rpf has ".0\r\n" (a bare key for GTA) and a repeated key with different values.
    auto stock = content("# Visual settings\r\nfoo 1.00\r\n.0\r\n\tbar,2\r\ndup 120.0\r\n// note\r\ndup 0.95\r\n");
    auto modded = content("foo 3.00\r\nbar 4\t# comment\r\n");
    const std::pair<const char*, sandloader::Bytes> archives[]{
        {"update/update.rpf",
         tree_fixture({{"common/data/visualsettings.dat", stock}, {"common/data/other.xml", content("<a/>")}})},
        {"update/update2.rpf", tree_fixture({{"common/data/timecycle/w_clear.xml", content("<b/>")}})},
        {"common.rpf", tree_fixture({{"data/visualsettings.dat", content("common 9\r\n")}})}};
    // Enhanced rpf.cache: HSHR header plus each archive's TOC sector.
    sandloader::Bytes cache(4096);
    cache[0] = 'H';
    cache[1] = 'S';
    cache[2] = 'H';
    cache[3] = 'R';
    for (std::size_t i = 0; i < std::size(archives); ++i) {
        write_file(root / archives[i].first, archives[i].second);
        std::copy_n(archives[i].second.begin(), 512, cache.begin() + 512 * (i + 1));
    }
    write_file(root / "rpf.cache", cache);
    auto mods = sandloader::layout::mods(root);
    write_file(mods / "VisualV/mod.json", content(R"({"schemaVersion":1,"name":"VisualV"})"));
    write_file(mods / "VisualV/update/update.rpf/common/data/visualsettings.dat", modded);
    const std::string update_file = "update/update.rpf/common/data/visualsettings.dat";
    const Candidates orders[]{
        {"update/update2.rpf/common/data/visualsettings.dat", update_file, "common.rpf/data/visualsettings.dat"},
        {update_file, "update/update2.rpf/common/data/visualsettings.dat", "common.rpf/data/visualsettings.dat"}};
    auto crypto = sandloader::Crypto::load(root / "SandLoader.keys");
    CHECK(parse(stock).size() == native_load(stock).size() && parse(stock).size() == 4);
    for (bool enabled : {false, true}) {
        auto ini = root / "SandLoader.ini";
        write_file(ini, content(enabled ? "[Mod:VisualV]\r\nEnabled=1\r\n" : "[Mod:VisualV]\r\nEnabled=0\r\n"));
        auto found = sandloader::discover(mods, ini);
        CHECK(found.packages.size() == 1 && found.packages[0].enabled == enabled);
        auto build = sandloader::build_patches(root, found, root / (enabled ? "on" : "off"), true);
        for (const auto& line : build.diagnostics) std::cerr << line << '\n';
        CHECK(build.failed_archives.empty());
        sandloader::PackageReader reader(root, found, build, crypto);
        for (const auto& order : orders) {
            auto file = reader.read_first(order);
            CHECK(file && file->archive_path == update_file && file->bytes == (enabled ? modded : stock));
            Table global = make_table(native_load(file->bytes));
            table = &global;
            mounted = [&reader, &order] { return reader.read_first(order); };
            checked = verified = false;
            unavailable = "Live visual settings are not ready";
            safe_hook(nullptr);
            CHECK(checked && verified && unavailable.empty() && expected.size() == (enabled ? 2u : 4u));
            free_table(global.values);
        }
    }
    mounted = nullptr;
    table = nullptr;
    checked = verified = false;
    fs::remove_all(root, ec);
}
}  // namespace
int main(int argc, char** argv) {
    try {
        parse_line = fake_parse;
        sort_values = sort;
        allocate = alloc;
        release = free_table;
        reload = do_reload;
        safe_original = safe;
        load_original = load;
        CHECK(parse(content("# comment\r\nfoo\t1.25\r\nbar -2 // comment\n")).size() == 2);
        CHECK(parse(content("foo 1\nfoo 2")).size() == 2);
        CHECK(parse(content("\tfoo,1")).size() == 1);
        CHECK(parse(content("foo 4.5f")).front().value == 4.5f);
        CHECK(parse(content(".0 ")).front().value == 0.f);
        // GTA ends a line at its CR: ".0\r\n" is a bare key, and nothing after a CR is part of the value.
        CHECK(parse(content(".0\r\nfoo 1\r\n")).size() == 1 && parse(content("foo 1\rjunk\nbar\r 2\n")).size() == 1);
        CHECK(parse(content("foo 5\r\n")).front().value == 5.f);
        CHECK(parse(content("bare\nfoo 1")).size() == 1);
        if (argc > 1) {
            CHECK(!parse(sandloader::read_loose(sandloader::fs::path(argv[1]))).empty());
            std::cout << "Installed VisualV file parsed\n";
        }
        if (argc > 2) {
            // Installed game (read-only): both archive baselines parse to exactly the entries GTA's loader keeps.
            auto game = sandloader::fs::path(argv[2]);
            auto crypto = sandloader::Crypto::load(game / "SandLoader.keys");
            for (auto [archive, entry] : {std::pair{"update/update.rpf", "common/data/visualsettings.dat"},
                                          {"common.rpf", "data/visualsettings.dat"}}) {
                sandloader::ArchiveFile file(game / archive);
                auto toc = sandloader::read_toc(file, 0, &crypto);
                auto index = toc.find(entry);
                CHECK(index);
                auto bytes = sandloader::read_binary(file, toc, *index, 0, &crypto);
                CHECK(parse(bytes).size() == native_load(bytes).size());
                std::cout << "Installed " << archive << " baseline parsed like GTA: " << parse(bytes).size()
                          << " entries\n";
            }
        }
        for (auto text : {"", "foo NaN", "foo", "foo 1bad", "foo 1e999"}) {
            bool rejected = false;
            try {
                parse(content(text));
            } catch (...) { rejected = true; }
            CHECK(rejected);
        }
        mounted = [] {
            return std::optional<sandloader::PackageFile>(
                {"update/update.rpf/common/data/visualsettings.dat", content("foo 2")});
        };
        Table global = make_table(parse(content("foo 2")));
        table = &global;
        changed = [] { ++notifications; };
        // Not verified yet: the package runtime has not been armed, so nothing is offered for switching.
        CHECK(status(0) == "Live visual settings are not ready" && !toggle_state(0));
        bool rejected = false;
        try {
            apply(content("foo 1"));
        } catch (...) { rejected = true; }  // Nothing switches before the table matched.
        CHECK(rejected && reloads == 0 && allocations == 1);
        safe_hook(nullptr);
        CHECK(checked && verified && safe_calls == 1 && reloads == 0 && notifications == 1 && unavailable.empty());
        CHECK(!toggle_state(1) && status(1).empty());
        request(1);
        safe_hook(nullptr);  // Without a package runtime a request changes nothing.
        CHECK(table->values[0].value == 2 && reloads == 0 && notifications == 1);
        // The package engine's visual step: a staged table replaces GTA's through the native reload.
        apply(content("foo 1"));
        CHECK(table->values[0].value == 1 && reloads == 1 && allocations == 1 && session_changed);
        rejected = false;
        try {
            apply(content("foo NaN"));
        } catch (...) { rejected = true; }
        CHECK(rejected && table->values[0].value == 1 && reloads == 1 && allocations == 1);
        reload = [] { return false; };
        rejected = false;
        try {
            apply(content("foo 3"));
        } catch (...) { rejected = true; }
        CHECK(rejected && table->values[0].value == 1 && allocations == 1);  // Old table kept, staged one released.
        reload = do_reload;
        // Later native reloads keep the session's table instead of the mounted file.
        CHECK(load_hook(table, "commoncrc:/data/visualsettings.dat") && table->values[0].value == 1);
        CHECK(allocations == 1);
        CHECK(!load_hook(table, "somewhere-else.dat"));
        checked = verified = false;
        table->values[0].value = 99;
        safe_hook(nullptr);
        // Do not switch visualsettings.dat over a mount we could not reproduce (the runtime makes those mods restart-only).
        CHECK(checked && !verified &&
              unavailable == "GTA's startup table (1 entries) differs from the mounted "
                             "update/update.rpf/common/data/visualsettings.dat (1 entries)");
        CHECK(status(0) == unavailable);
        rejected = false;
        try {
            apply(content("foo 1"));
        } catch (...) { rejected = true; }
        CHECK(rejected && table->values[0].value == 99 && reloads == 1);
        checked = false;
        mounted = [] { return std::optional<sandloader::PackageFile>(); };
        safe_hook(nullptr);
        CHECK(checked && !verified && unavailable == "no mounted visualsettings.dat");
        free_table(table->values);
        CHECK(allocations == 0);
        mounted_baseline();
        CHECK(allocations == 0);
        std::cout << "Native staging, baseline validation and reload rollback tests passed\n";
        std::cout << "Mounted visualsettings baseline (update + update2, mod disabled and enabled at startup) passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
