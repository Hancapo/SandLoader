#include "game/native_settings.cpp"
#include "game/native_settings_clouds.cpp"
#include "game/native_settings_objects.cpp"
#include "game/native_settings_timecycle.cpp"
#include "game/native_settings_weather.cpp"
#include <charconv>
#include <iostream>
#include <sstream>
#include <map>
#include <fstream>
#include "nlohmann/json.hpp"
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
namespace {
std::size_t object_size = 28;
bool reject = false;
unsigned initializations = 0, parses = 0;
std::string_view memory_contents(const char* filename) {
    std::string_view path = filename;
    CHECK(path.starts_with("memory:$"));
    path.remove_prefix(8);
    std::uintptr_t pointer = 0;
    auto address = std::from_chars(path.data(), path.data() + path.size(), pointer, 16);
    CHECK(address.ec == std::errc{} && *address.ptr == ',');
    std::size_t size = 0;
    auto length = std::from_chars(address.ptr + 1, path.data() + path.size(), size);
    CHECK(length.ec == std::errc{} && std::string_view(length.ptr).starts_with(",0:SandLoader."));
    return {reinterpret_cast<const char*>(pointer), size};
}
void sanitize_memory(const char* filename) {
    auto bytes = memory_contents(filename);
    std::memset(const_cast<char*>(bytes.data()), 0, bytes.size());
}
struct SanitizeOnReturn {
    const char* path;
    ~SanitizeOnReturn() { sanitize_memory(path); }
};
void construct(void* target) { std::memset(target, 5, object_size); }
void initialize(void*, void*, void* target) {
    ++initializations;
    CHECK(static_cast<std::uint8_t*>(target)[0] == 5);
    static_cast<std::uint8_t*>(target)[1] = 9;  // Only fields with metadata defaults are visited.
}
bool parse(void*, const char* filename, const char* extension, void*, void* target, bool check_root, void* options) {
    SanitizeOnReturn sanitize{filename};
    ++parses;
    CHECK(check_root && options == nullptr && extension == std::string_view{});
    CHECK(std::string_view(filename).ends_with(",0:SandLoader.xml"));
    CHECK(memory_contents(filename) == "<Settings/>");
    static_cast<std::uint8_t*>(target)[0] = 1;  // The parser leaves omitted fields at their initialized defaults.
    return !reject;
}
struct Allocated {
    std::uint64_t marker;
    int* values;
    std::uint16_t count, capacity;
};
unsigned allocations = 0;
bool reject_constructor = false;
void construct_owned(void* target) {
    std::memset(target, 0, object_size);
    auto& object = *static_cast<Allocated*>(target);
    object.marker = 0x11;
    if (object_size == 952) {
        object.values = new int[1]{0};
        object.count = object.capacity = 1;
        ++allocations;
    }
    if (reject_constructor) throw std::runtime_error("fixture constructor failure");
}
void destroy_owned(void* target) {
    auto& object = *static_cast<Allocated*>(target);
    if (object.values) {
        delete[] object.values;
        object.values = nullptr;
        --allocations;
    }
}
bool parse_owned(void* manager, const char* path, const char* extension, void* descriptor, void* target,
                 bool check_root, void* options) {
    CHECK(static_cast<Allocated*>(target)->marker == 0x11);
    CHECK((static_cast<Allocated*>(target)->values != nullptr) == (object_size == 952));
    auto result = parse(manager, path, extension, descriptor, target, check_root, options);
    auto& object = *static_cast<Allocated*>(target);
    destroy_owned(target);
    object.values = new int[2]{42, 43};
    object.count = object.capacity = 2;
    ++allocations;
    return result;
}
void owned_changes(const sandloader::Bytes& xml) {
    int manager = 0, descriptor = 0;
    for (auto size : {88u, 952u}) {
        object_size = size;
        sandloader::Bytes live(size);
        construct_owned(live.data());
        auto& object = *reinterpret_cast<Allocated*>(live.data());
        destroy_owned(live.data());
        object.values = new int[1]{7};
        object.count = object.capacity = 1;
        ++allocations;
        auto original = object.values;
        auto prepare = [&] {
            return sandloader::stage_owned(live.data(), size, &manager, &descriptor, xml, construct_owned,
                                           destroy_owned, parse_owned);
        };
        {
            auto change = prepare();
            auto next = static_cast<Allocated*>(change->staged_object())->values;
            CHECK(allocations == 2 && object.values == original && *original == 7);
            change->commit();
            CHECK(object.values == next && *next == 42 && *original == 7 && allocations == 2);
            change->rollback();
            CHECK(object.values == original && *original == 7 && allocations == 2);
            change->rollback();
            object.marker = 0x99;
            bool refused = false;
            try {
                change->commit();
            } catch (...) { refused = true; }
            CHECK(refused && object.values == original);
            object.marker = 0x11;
            change->commit();
            auto marker = object.marker;
            object.marker = 0x99;
            refused = false;
            try {
                change->rollback();
            } catch (...) { refused = true; }
            CHECK(refused && object.values == next);
            object.marker = marker;
            change->rollback();
        }
        CHECK(allocations == 1 && object.values == original && *object.values == 7);
        reject = true;
        bool refused = false;
        try {
            prepare();
        } catch (...) { refused = true; }
        reject = false;
        CHECK(refused && allocations == 1 && object.values == original);
        reject_constructor = true;
        refused = false;
        try {
            prepare();
        } catch (...) { refused = true; }
        reject_constructor = false;
        CHECK(refused && allocations == 1 && object.values == original);
        {
            auto change = prepare();
            change->commit();
            CHECK(allocations == 2 && *original == 7);  // Old readers can still finish while the change is retained.
        }  // Models retirement after the caller has drained those readers.
        CHECK(allocations == 1 && *object.values == 42);
        destroy_owned(live.data());
        CHECK(allocations == 0);
    }
}
unsigned switch_destructors = 0;
void construct_switch(void* target) {
    // The containing manager has live state and references outside its serialized tail.
    auto bytes = static_cast<std::uint8_t*>(target);
    CHECK(std::all_of(bytes, bytes + 784, [](auto v) { return v == 0; }));
    std::fill(bytes, bytes + 576, 9);
}
void destroy_switch(void* target) {
    CHECK(static_cast<std::uint8_t*>(target)[1] == 9);
    ++switch_destructors;
}
bool parse_switch(void* manager, const char* path, const char* extension, void* descriptor, void* target, bool root,
                  void* options) {
    auto result = parse(manager, path, extension, descriptor, target, root, options);
    auto bytes = static_cast<std::uint8_t*>(target);
    CHECK(std::all_of(bytes + 576, bytes + 784, [](auto v) { return v == 0; }));
    bytes[576] = 42;
    bytes[783] = 43;
    return result;
}
void switch_changes(const sandloader::Bytes& xml) {
    int manager = 0, descriptor = 0;
    sandloader::Bytes live(784, 7);
    auto prepare = [&] {
        return sandloader::stage_player_switch(live.data(), &manager, &descriptor, xml, construct_switch,
                                               destroy_switch, parse_switch);
    };
    auto change = prepare();
    CHECK(live == sandloader::Bytes(784, 7) && switch_destructors == 1);
    CHECK(change.target == live.data() + 576 && change.after.size() == 208);
    // Simulate a switch advancing after preparation: its manager state must survive.
    live[0] = 55;
    live[575] = 66;
    change.commit();
    CHECK(live[0] == 55 && live[575] == 66 && live[576] == 42 && live[783] == 43);
    CHECK(std::all_of(live.begin() + 577, live.begin() + 783, [](auto v) { return v == 0; }));
    change.rollback();
    CHECK(live[0] == 55 && live[575] == 66);
    CHECK(std::all_of(live.begin() + 576, live.end(), [](auto v) { return v == 7; }));
    auto before = live;
    reject = true;
    bool refused = false;
    try {
        prepare();
    } catch (...) { refused = true; }
    reject = false;
    CHECK(refused && live == before && switch_destructors == 2);
}
struct Attribute {
    const char* key;
    union {
        const char* value;
        std::int64_t integer;
        double number;
    };
    std::uint8_t type = 0, flags = 0;
};
static_assert(offsetof(Attribute, type) == 16);
const char* attribute_text(void* pointer, char* buffer, int size, bool copy) {
    CHECK(!copy && size >= 384);
    auto& attr = *static_cast<Attribute*>(pointer);
    if (!attr.type) return attr.value;
    std::string text;
    if (attr.type == 1)
        text =
            (attr.flags & 8) ? std::to_string(static_cast<std::uint64_t>(attr.integer)) : std::to_string(attr.integer);
    else if (attr.type == 2)
        text = std::to_string(attr.number);
    else {
        CHECK(attr.type == 3);
        text = attr.integer ? "true" : "false";
    }
    CHECK(text.size() < static_cast<std::size_t>(size));
    std::memcpy(buffer, text.c_str(), text.size() + 1);
    return buffer;
}
struct Node {
    Attribute name;
    Attribute count;
};
Node cycle{{"name", "CLEAR"}, {"regions", "2"}};
Node regions[]{{{"name", "GLOBAL"}, {}}, {{"name", "URBAN"}, {}}};
void* tree_root = &cycle;
unsigned cycle_initializations = 0, trees_destroyed = 0, trees_released = 0;
bool reject_tree = false, skip_cycle = false, extra_region = false, missing_region = false;
struct Variable {
    std::uint8_t unused[64]{};
    const char* text = "1 2";
    std::uint32_t length = 4, capacity = 4;
} variable;
bool omit_variable = false;
void* load_tree(void*, const char* path, const char* extension, void* options) {
    CHECK(std::string_view(path).starts_with("memory:$") && std::string_view(extension) == "xml" && !options);
    CHECK(memory_contents(path) == "<Settings/>");
    sanitize_memory(path);  // Enhanced LoadTree sanitizes its memory-device storage before returning.
    return reject_tree ? nullptr : &tree_root;
}
void destroy_tree(void* tree) {
    CHECK(tree == &tree_root);
    ++trees_destroyed;
}
void release_tree(void* tree) {
    CHECK(tree == &tree_root);
    ++trees_released;
}
void* attribute(void* node, const char* key) {
    auto value = static_cast<Node*>(node);
    return std::string_view(key) == "name" ? &value->name : &value->count;
}
void* child(void*, const char* name, void* previous, bool exact) {
    CHECK(exact);
    if (std::string_view(name) == "cycle") return &cycle;
    if (std::string_view(name) == "light") return omit_variable ? nullptr : &variable;
    CHECK(std::string_view(name) == "region");
    if (!previous) return regions;
    if (previous == regions) return missing_region ? nullptr : regions + 1;
    return extra_region ? regions : nullptr;
}
std::uint32_t hash(unsigned context, const char* name) {
    CHECK(context == 0);
    return std::string_view(name) == "CLEAR" ? 123 : std::string_view(name) == "GLOBAL" ? 1 : 2;
}
void initialize_cycle(void* target, const char* path) {
    ++cycle_initializations;
    CHECK(std::string_view(path).starts_with("memory:$"));
    CHECK(memory_contents(path) == "<Settings/>");
    sanitize_memory(path);
    auto bytes = static_cast<std::uint8_t*>(target);
    // Omitted XML variables must be reset, not inherited from the old cycle.
    std::fill(bytes, bytes + 22464, 0);
    if (skip_cycle) return;
    bytes[0] = 42;
    auto name = hash(0, cycle.name.value);
    std::memcpy(bytes + 22464, &name, 4);
}
void cycle_changes(const sandloader::Bytes& xml) {
    int manager = 0;
    sandloader::Bytes live(22496, 7);
    std::uint32_t name = 123;
    std::memcpy(live.data() + 22464, &name, 4);
    const std::uint32_t region_hashes[]{1, 2};
    const char* names[]{"light"};
    sandloader::XmlParser parser{load_tree, destroy_tree, release_tree, attribute, child, hash, attribute_text};
    auto prepare = [&] {
        return sandloader::stage_timecycle(live.data(), &manager, xml, region_hashes, names, parser, initialize_cycle);
    };
    auto before = live;
    auto change = prepare();
    CHECK(std::string(xml.begin(), xml.end()) == "<Settings/>");
    CHECK(live == before && cycle_initializations == 1 && trees_destroyed == 1 && trees_released == 1);
    change.commit();
    CHECK(live[0] == 42 && live[1] == 0 && live.back() == 7);
    change.rollback();
    CHECK(live == before);
    auto refuse = [&] {
        bool rejected = false;
        try {
            prepare();
        } catch (...) { rejected = true; }
        CHECK(rejected && live == before);
    };
    for (auto count : {"0", "3", "-1", "2junk", "99999999999999999999"}) {
        cycle.count.value = count;
        refuse();
    }
    cycle.count.value = "2";
    cycle.name.value = nullptr;
    refuse();
    cycle.name.value = "CLEAR";
    regions[0].name.value = "URBAN";
    refuse();
    regions[0].name.value = "GLOBAL";
    extra_region = true;
    refuse();
    extra_region = false;
    missing_region = true;
    refuse();
    missing_region = false;
    variable.text = nullptr;
    refuse();
    variable.text = "1 2";
    variable.length = 0;
    refuse();
    variable.length = 3;
    refuse();
    variable.length = 4;
    CHECK(cycle_initializations == 1);
    reject_tree = true;
    refuse();
    reject_tree = false;
    skip_cycle = true;
    refuse();
    skip_cycle = false;
    CHECK(cycle_initializations == 2 && trees_destroyed == trees_released);
    live[22464] ^= 1;
    before = live;
    refuse();
    CHECK(cycle_initializations == 2);
    live = change.before;
    omit_variable = true;
    auto omitted = prepare();
    omitted.commit();
    CHECK(live[1] == 0);
    omit_variable = false;
}
unsigned fire_streams = 0;
bool fail_fire_open = false, repeat_fire_token = false;
void* open_fire(void* asset, const char* path, const char* extension, bool read, unsigned char policy) {
    CHECK(asset == reinterpret_cast<void*>(1) && read && policy == 1 && std::string_view(extension) == "dat");
    CHECK(std::string_view(path).ends_with(".dat"));
    if (fail_fire_open) return nullptr;
    ++fire_streams;
    return new std::istringstream(std::string(memory_contents(path)));
}
void close_fire(void* stream) {
    delete static_cast<std::istringstream*>(stream);
    --fire_streams;
}
void initialize_fire(void* tokenizer, const char* name, void* stream) {
    CHECK(*static_cast<void**>(tokenizer) == reinterpret_cast<void*>(2) && std::string_view(name) == "fireFx");
    std::memcpy(static_cast<std::uint8_t*>(tokenizer) + 24, &stream, sizeof(stream));
}
std::istringstream& fire_stream(void* tokenizer) {
    return **reinterpret_cast<std::istringstream**>(static_cast<std::uint8_t*>(tokenizer) + 24);
}
unsigned fire_token(void* tokenizer, char* output, int limit) {
    std::string token;
    if (repeat_fire_token)
        token = "unused";
    else if (!(fire_stream(tokenizer) >> token))
        return 0;
    CHECK(token.size() < static_cast<std::size_t>(limit));
    std::memcpy(output, token.c_str(), token.size() + 1);
    return static_cast<unsigned>(token.size());
}
float fire_number(void* tokenizer, bool required) {
    CHECK(required);
    char token[32]{};
    if (!fire_token(tokenizer, token, sizeof(token))) return 0;
    return static_cast<float>(std::strtod(token, nullptr));
}
void fire_skip(void* tokenizer) {
    std::string discarded;
    std::getline(fire_stream(tokenizer), discarded);
}
int fire_group(const char* name) {
    if (std::string_view(name) == "WOOD") return 1;
    if (std::string_view(name) == "METAL") return 2;
    if (std::string_view(name) == "BAD_INDEX") return 69;
    return -1;
}
std::uint32_t fire_hash(unsigned context, const char* name) {
    CHECK(context == 0 && std::string_view(name) == "fire_map");
    return 42;
}
sandloader::Bytes bytes(std::string_view text) { return {text.begin(), text.end()}; }
void fire_changes() {
    sandloader::FireParser parser{reinterpret_cast<void*>(1),
                                  reinterpret_cast<void*>(2),
                                  open_fire,
                                  close_fire,
                                  initialize_fire,
                                  fire_number,
                                  fire_token,
                                  fire_skip,
                                  fire_group,
                                  fire_hash};
    sandloader::FireSettings live{};
    live.version = 9;
    live.groups[3] = {7, 8, 9, 10};
    auto before = live;
    std::vector<sandloader::Bytes> files{
        bytes("1\nFIREFX_INFO_START\nWOOD 1 2 3 fire_map\nMETAL 4 5 6 -\nFIREFX_INFO_END\n"),
        bytes("2\n# comment\nFIREFX_INFO_START\nUNKNOWN bad values ignored\nWOOD 10 20 30 -\nFIREFX_INFO_END\n")};
    auto change = sandloader::stage_fire(&live, files, parser);
    CHECK(fire_streams == 0 && std::memcmp(&live, &before, sizeof(live)) == 0);
    change.commit();
    CHECK(live.version == 2 && live.groups[1].flammability == 10 && live.groups[1].burn_time == 20 &&
          live.groups[1].effect == 0);
    CHECK(live.groups[2].burn_strength == 6 && live.groups[3].burn_time == 0 && live.groups[3].effect == 0);
    change.rollback();
    CHECK(std::memcmp(&live, &before, sizeof(live)) == 0);
    auto lower = sandloader::stage_fire(&live, std::span(files).first(1), parser);
    lower.commit();
    CHECK(live.version == 1 && live.groups[1].flammability == 1 && live.groups[1].effect == 42 &&
          live.groups[3].effect == 0);
    lower.rollback();
    auto commented = files.front();
    auto header = bytes("# VisualV fixture header\n");
    commented.insert(commented.begin(), header.begin(), header.end());
    auto with_header = sandloader::stage_fire(&live, std::array{commented}, parser);
    with_header.commit();
    CHECK(live.version == 0 && live.groups[1].effect == 42);  // Native GetFloat sees the leading comment token.
    with_header.rollback();
    auto refuse = [&](std::vector<sandloader::Bytes> input) {
        bool rejected = false;
        try {
            sandloader::stage_fire(&live, input, parser);
        } catch (...) { rejected = true; }
        CHECK(rejected && fire_streams == 0 && std::memcmp(&live, &before, sizeof(live)) == 0);
    };
    for (auto text : {"1 FIREFX_INFO_START WOOD 1 2 3 fire_map", "1 FIREFX_INFO_START WOOD 1 2 3",
                      "1 FIREFX_INFO_START WOOD 1e999 2 3 - FIREFX_INFO_END",
                      "1 FIREFX_INFO_START BAD_INDEX 1 2 3 - FIREFX_INFO_END"})
        refuse({bytes(text)});
    refuse({{}, files.front()});
    refuse({sandloader::Bytes{'a', 0}});
    fail_fire_open = true;
    refuse(files);
    fail_fire_open = false;
    repeat_fire_token = true;
    refuse(files);
    repeat_fire_token = false;
    auto empty = sandloader::stage_fire(&live, {}, parser);
    empty.commit();
    sandloader::FireSettings zero{};
    CHECK(std::memcmp(&live, &zero, sizeof(live)) == 0);
    empty.rollback();
}
void datafile_order() {
    sandloader::Bytes records(168 * 4), manager(16);
    auto pointer = records.data();
    std::memcpy(manager.data(), &pointer, sizeof(pointer));
    std::uint16_t count = 4;
    std::memcpy(manager.data() + 8, &count, 2);
    std::memcpy(manager.data() + 10, &count, 2);
    for (unsigned i = 0; i < 4; ++i) {
        auto record = records.data() + 168 * i;
        auto path = "COMMON:/DATA/FILE" + std::to_string(i) + ".dat";
        std::memcpy(record, path.c_str(), path.size() + 1);
        unsigned type = i == 1 ? 29 : 172;
        std::memcpy(record + 144, &type, 4);
        std::memcpy(record + 148, &i, 4);
    }
    CHECK(sandloader::datafile_paths(manager.data(), 172) ==
          std::vector<std::string>({"common:/data/file3.dat", "common:/data/file2.dat", "common:/data/file0.dat"}));
    CHECK(sandloader::datafile_paths(manager.data(), 28).empty());
    int invalid = 0;
    std::memcpy(records.data() + 168 * 3 + 148, &invalid, 4);
    bool rejected = false;
    try {
        sandloader::datafile_paths(manager.data(), 172);
    } catch (...) { rejected = true; }
    CHECK(rejected);
    invalid = -1;
    std::memcpy(records.data() + 168 * 3 + 148, &invalid, 4);
    CHECK(sandloader::datafile_paths(manager.data(), 172).empty());
    for (unsigned type : {27u, 28u, 29u, 43u}) {
        for (unsigned i = 0; i < 4; ++i) {
            std::memcpy(records.data() + 168 * i + 144, &type, 4);
            std::memcpy(records.data() + 168 * i + 148, &i, 4);
        }
        auto result = sandloader::datafile_paths(manager.data(), type);
        CHECK(result.front() == "common:/data/file0.dat" && result.size() == (type == 43 ? 1 : 4));
        if (type != 43) CHECK(result.back() == "common:/data/file3.dat");
    }
}
struct TimeNode {
    std::uint8_t unused[64]{};
    const char* text{};
    std::uint32_t length{}, capacity{};
    std::map<std::string, std::string> attributes;
    std::vector<std::pair<std::string, TimeNode*>> children;
    Attribute temporary{};
};
void* time_root = nullptr;
unsigned time_trees = 0;
void* load_time(void*, const char* path, const char* extension, void* options) {
    SanitizeOnReturn sanitize{path};
    CHECK(memory_contents(path) == "<Settings/>" && std::string_view(extension) == "xml" && !options);
    ++time_trees;
    return &time_root;
}
void destroy_time(void* tree) { CHECK(tree == &time_root); }
void release_time(void* tree) {
    CHECK(tree == &time_root);
    --time_trees;
}
void* time_attribute(void* pointer, const char* key) {
    auto& node = *static_cast<TimeNode*>(pointer);
    auto found = node.attributes.find(key);
    if (found == node.attributes.end()) return nullptr;
    node.temporary = {key, found->second.c_str()};
    std::int64_t integer = 0;
    const auto& text = found->second;
    auto parsed = std::from_chars(text.data(), text.data() + text.size(), integer);
    if (parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size()) {
        node.temporary.integer = integer;
        node.temporary.type = 1;
    }
    return &node.temporary;
}
void* time_child(void* pointer, const char* key, void* previous, bool exact) {
    CHECK(exact);
    bool after = previous == nullptr;
    for (const auto& [name, child] : static_cast<TimeNode*>(pointer)->children) {
        if (after && name == key) return child;
        if (child == previous) after = true;
    }
    return nullptr;
}
std::uint32_t time_hash(unsigned context, const char* value) {
    CHECK(!context);
    std::string_view name = value;
    return name == "GLOBAL" ? 1 : name == "URBAN" ? 2 : name == "underwater" ? 3 : 99;
}
void typed_attributes(const sandloader::Bytes& xml) {
    TimeNode root;
    root.attributes["value"] = "14";
    time_root = &root;
    sandloader::XmlParser parser{load_time,  destroy_time, release_time,  time_attribute,
                                 time_child, time_hash,    attribute_text};
    int manager = 0;
    sandloader::XmlTree tree(&manager, xml, parser);
    auto value = tree.attribute(tree.root(), "value");
    CHECK(value != reinterpret_cast<const char*>(14));
    CHECK(value && std::string_view(value) == "14");
    CHECK(!tree.attribute(tree.root(), "missing"));
    root.attributes["value"] = "0";
    CHECK(std::string_view(tree.attribute(tree.root(), "value")) == "0");
    for (int i = 0; i < 100; ++i) {
        root.attributes["value"] = std::to_string(i);
        CHECK(std::string_view(tree.attribute(tree.root(), "value")) == std::to_string(i));
    }
    CHECK(std::string_view(value) == "14");
    Node node{};
    time_root = &node;
    parser.attribute = attribute;
    node.count.integer = INT64_MIN;
    node.count.type = 1;
    CHECK(std::string_view(tree.attribute(tree.root(), "value")) == "-9223372036854775808");
    node.count.integer = -1;
    node.count.flags = 8;
    CHECK(std::string_view(tree.attribute(tree.root(), "value")) == "18446744073709551615");
    node.count.number = 1.25;
    node.count.type = 2;
    CHECK(std::string_view(tree.attribute(tree.root(), "value")) == "1.250000");
    node.count.integer = 1;
    node.count.type = 3;
    CHECK(std::string_view(tree.attribute(tree.root(), "value")) == "true");
    node.count.integer = 0;
    CHECK(std::string_view(tree.attribute(tree.root(), "value")) == "false");
    node.count.type = 4;
    bool refused = false;
    try {
        tree.attribute(tree.root(), "value");
    } catch (const std::exception&) { refused = true; }
    CHECK(refused);
}
void time_changes(const sandloader::Bytes& xml) {
    TimeNode root, sun, moon, region;
    root.attributes["mode"] = "dynamic";
    sun.attributes["sun_roll"] = "122";
    moon.attributes["moon_wobble_freq"] = "2";
    region.attributes["name"] = "URBAN";
    root.children = {{"suninfo", &sun}, {"mooninfo", &moon}};
    std::array<TimeNode, 13> sample_nodes;
    for (std::size_t i = 0; i < sample_nodes.size(); ++i) {
        auto& sample = sample_nodes[i];
        sample.attributes["hour"] = std::to_string(i);
        sample.attributes["uw_tc_mod"] = "underwater";
        root.children.emplace_back("sample", &sample);
    }
    sample_nodes[0].attributes["duration"] = "4";
    root.children.emplace_back("region", &region);
    time_root = &root;
    std::int32_t mode = 1;
    int manager = 0;
    std::array<sandloader::ClockSample, 13> clock;
    clock.fill({7, 8, 9});
    std::array<sandloader::CycleSample, 13> cycle;
    cycle.fill({7, 8});
    std::array<float, 6> sky;
    sky.fill(7);
    std::array<std::uint32_t, 2> regions{1, 2};
    sandloader::TimeTargets targets{
        &mode, clock, cycle, regions, {&sky[0], &sky[1], &sky[2], &sky[3], &sky[4], &sky[5]}};
    sandloader::XmlParser parser{load_time,  destroy_time, release_time,  time_attribute,
                                 time_child, time_hash,    attribute_text};
    auto prepare = [&] { return sandloader::stage_time(targets, &manager, xml, parser); };
    auto changes = prepare();
    CHECK(time_trees == 0 && mode == 1 && clock[0].hour == 7 && cycle[0].hour == 7 && sky[0] == 7);
    for (auto& change : changes) change.commit();
    CHECK(mode == 0 && clock[0].hour == 0 && clock[0].duration == 4 && clock[0].underwater == 3);
    CHECK(clock[12].hour == 12 && clock[12].duration == 0 && cycle[0].duration == 4 && cycle[12].hour == 12);
    CHECK(std::abs(sky[0] - 2.1293018f) < 0.000001f && sky[1] == 0 && sky[2] == 0 && sky[3] == 2 && sky[4] == 0 &&
          sky[5] == 0);
    for (auto i = changes.rbegin(); i != changes.rend(); ++i) i->rollback();
    CHECK(mode == 1 && clock[0].hour == 7 && clock[0].underwater == 9 && cycle[0].duration == 8 && sky[0] == 7);
    auto refuse = [&] {
        bool rejected = false;
        try {
            prepare();
        } catch (...) { rejected = true; }
        CHECK(rejected && !time_trees && mode == 1 && clock[0].hour == 7 && cycle[0].hour == 7 && sky[0] == 7);
    };
    root.attributes["mode"] = "unknown";
    refuse();
    root.attributes["mode"] = "dynamic";
    sample_nodes[1].attributes["hour"] = "0";
    refuse();
    sample_nodes[1].attributes["hour"] = "1";
    sample_nodes[0].attributes["duration"] = "-1";
    refuse();
    sample_nodes[0].attributes["duration"] = "4";
    sun.attributes["sun_roll"] = "nan";
    refuse();
    sun.attributes["sun_roll"] = "122";
    region.attributes["name"] = "OTHER";
    refuse();
    region.attributes["name"] = "URBAN";
    root.children.emplace_back("sample", &sun);
    refuse();
    root.children.pop_back();
    root.children.erase(root.children.begin() + 2);
    refuse();
    root.children.insert(root.children.begin() + 2, {"sample", &sample_nodes[0]});
    changes = prepare();
    clock[0].hour = 6;
    bool rejected = false;
    try {
        for (auto& change : changes) change.commit();
    } catch (...) {
        rejected = true;
        for (auto i = changes.rbegin(); i != changes.rend(); ++i) i->rollback();
    }
    CHECK(rejected && mode == 1 && clock[0].hour == 6 && cycle[0].hour == 7 && sky[0] == 7);
}
void* load_modifiers(void*, const char* path, const char* extension, void* options) {
    SanitizeOnReturn sanitize{path};
    CHECK(!memory_contents(path).empty() && std::string_view(extension) == "xml" && !options);
    ++time_trees;
    return &time_root;
}
void modifier_parsing() {
    TimeNode root, first, second, a, b, shadow;
    first.attributes = {{"name", "GLOBAL"}, {"userFlags", "42"}};
    second.attributes = {{"name", "GLOBAL"}};
    root.children = {{"modifier", &first}, {"modifier", &second}};
    a.text = "1.25 -2.5";
    a.length = static_cast<std::uint32_t>(std::strlen(a.text) + 1);
    b.text = "+3 4 ignored";
    b.length = static_cast<std::uint32_t>(std::strlen(b.text) + 1);
    shadow.text = "99 99";
    shadow.length = 6;
    first.children = {{"beta", &b}, {"alpha", &a}, {"alpha", &shadow}};
    time_root = &root;
    sandloader::XmlParser parser{load_modifiers, destroy_time, release_time,  time_attribute,
                                 time_child,     time_hash,    attribute_text};
    const char* variables[]{"alpha", "beta"};
    int manager = 0;
    std::vector<sandloader::Bytes> files{sandloader::Bytes(1400000, ' ')};
    auto prepare = [&] { return sandloader::parse_modifiers(&manager, files, variables, parser); };
    auto catalog = prepare();
    CHECK(catalog.size() == 2 && catalog[0].hash == 1 && catalog[1].hash == 1 && catalog[0].flags == 42 &&
          !catalog[1].flags);
    CHECK(catalog[0].values == std::vector<sandloader::ModifierValue>({{0, 1.25f, -2.5f}, {1, 3, 4}}) &&
          catalog[1].values.empty() && !time_trees);
    auto refuse = [&] {
        bool rejected = false;
        try {
            prepare();
        } catch (...) { rejected = true; }
        CHECK(rejected && !time_trees);
    };
    first.attributes.erase("name");
    refuse();
    first.attributes["name"] = "GLOBAL";
    a.text = "1";
    a.length = 2;
    refuse();
    a.text = "nan 0";
    a.length = 6;
    refuse();
    a.text = nullptr;
    refuse();
    a.text = "1 2";
    a.length = 4;
    files[0].resize(16 * 1024 * 1024 + 1, ' ');
    refuse();
}
}  // namespace
unsigned weather_destroys = 0;
sandloader::WeatherGpu weather_gpu[2]{};
sandloader::WeatherType weather_types[2]{};
sandloader::WeatherCycle weather_cycles[2]{};
bool weather_reject = false;
bool weather_new_resource = false;
std::uint32_t weather_hash(unsigned, const char* name) {
    std::uint32_t value = 2166136261;
    while (*name) value = (value ^ static_cast<unsigned char>(*name++)) * 16777619;
    return value;
}
void weather_construct(void* object) { std::memset(object, 0, sizeof(sandloader::WeatherDocument)); }
void weather_destroy(void*) { ++weather_destroys; }
bool weather_parse(void*, const char* path, const char*, void*, void* object, bool root, void* options) {
    SanitizeOnReturn sanitize{path};
    CHECK(root && options && (static_cast<std::uint32_t*>(options)[1] & 0x02000000));
    auto& document = *static_cast<sandloader::WeatherDocument*>(object);
    document.gpu = {weather_gpu, 1, 1};
    document.types = {weather_types, 1, 1};
    document.cycles = {weather_cycles, 1, 1};
    bool next = memory_contents(path) == "next";
    weather_gpu[0].wind = next ? 0.5f : 0.35f;
    weather_types[0].first[0] = next ? 1.0f : 0.75f;
    if (next && weather_new_resource) weather_gpu[0].render = {"other", 5, 6};
    weather_types[0].drop = {next ? "RAIN" : "-", static_cast<std::uint16_t>(next ? 4 : 1),
                             static_cast<std::uint16_t>(next ? 5 : 2)};
    weather_cycles[0].duration = next ? 2 : 1;
    return !weather_reject;
}
void weather_type(void* object, const sandloader::WeatherType* type) {
    auto bytes = static_cast<std::uint8_t*>(object);
    auto& count = *reinterpret_cast<unsigned*>(bytes);
    auto record = bytes + 4 + 196 * count++;
    *reinterpret_cast<unsigned*>(record) = weather_hash(0, type->name.data);
    std::memcpy(record + 4, type->first.data(), 32);
    std::strcpy(reinterpret_cast<char*>(record + 128), type->timecycle.data);
}
void weather_changes() {
    auto string = [](const char* s) {
        return sandloader::WeatherString{s, static_cast<std::uint16_t>(std::strlen(s)),
                                         static_cast<std::uint16_t>(std::strlen(s) + 1)};
    };
    weather_gpu[0].name = string("RAIN");
    weather_gpu[0].system = 0;
    weather_gpu[0].drive = 1;
    weather_gpu[0].wind = 0.35f;
    weather_gpu[0].gravity = -12;
    weather_gpu[0].emitter = string("common:/rain_emitter");
    weather_gpu[0].render = string("common:/rain_render");
    weather_types[0].name = string("RAIN");
    weather_types[0].timecycle = string("common:/w_rain");
    weather_types[0].first[0] = 0.75f;
    weather_cycles[0].name = string("RAIN");
    weather_cycles[0].duration = 1;
    sandloader::Bytes live(7400, 0), manager(200, 0);
    weather_type(live.data(), weather_types);
    *reinterpret_cast<unsigned*>(live.data() + 6276) = 1;
    live[6536] = 1;
    *reinterpret_cast<unsigned*>(live.data() + 6792) = 100;
    *reinterpret_cast<unsigned*>(live.data() + 6816) = 100;
    std::fill(live.begin() + 6820, live.end(), 0x71);  // Active transitions and script weather state.
    std::array<sandloader::Bytes, 3> gpu{sandloader::Bytes(4896), sandloader::Bytes(4896), sandloader::Bytes(4896)};
    *reinterpret_cast<unsigned*>(gpu[0].data()) = 1;
    auto header = reinterpret_cast<sandloader::WeatherGpuHeader*>(gpu[0].data() + 48);
    *header = {weather_hash(0, "RAIN"), 1, 0.35f, -12};
    int descriptor = 0;
    sandloader::WeatherFunctions functions{weather_construct, weather_destroy, weather_parse, weather_type,
                                           weather_hash};
    unsigned particle_requests = 0;
    auto particles = [&](std::uint8_t* slot, std::string_view emitter, std::string_view render,
                         std::vector<sandloader::NativeScalarChange>&) {
        CHECK(slot == gpu[0].data() + 48 && emitter == "common:/rain_emitter" && render == "common:/rain_render");
        ++particle_requests;
    };
    std::vector<sandloader::Bytes> before{{'o', 'l', 'd'}}, after{{'n', 'e', 'x', 't'}};
    auto prepare = [&] {
        return sandloader::stage_weather(live.data(), {gpu[0].data(), gpu[1].data(), gpu[2].data()}, manager.data(),
                                         &descriptor, before, after, functions, particles);
    };
    auto original = live;
    auto old_gpu = gpu;
    auto changes = prepare();
    CHECK(weather_destroys == 2 && live == original && gpu == old_gpu && particle_requests == 1);
    for (auto& change : changes) change.commit();
    CHECK(header->wind == 0.5f && *reinterpret_cast<float*>(live.data() + 8) == 1.0f);
    CHECK(live[6536] == 2 && *reinterpret_cast<unsigned*>(live.data() + 6816) == 200);
    *reinterpret_cast<unsigned*>(live.data() + 6792) = 300;  // visualsettings reload follows weather-table commit.
    auto duration = sandloader::stage_weather_duration(live.data());
    duration.commit();
    CHECK(*reinterpret_cast<unsigned*>(live.data() + 6816) == 600);
    *reinterpret_cast<unsigned*>(live.data() + 6792) = 100;
    duration.rollback();
    CHECK(*reinterpret_cast<unsigned*>(live.data() + 6816) == 200);
    *reinterpret_cast<unsigned*>(live.data() + 6792) = 0x80000000u;
    bool clock_rejected = false;
    try {
        sandloader::stage_weather_duration(live.data());
    } catch (const std::exception&) { clock_rejected = true; }
    CHECK(clock_rejected && *reinterpret_cast<unsigned*>(live.data() + 6816) == 200);
    *reinterpret_cast<unsigned*>(live.data() + 6792) = 100;
    CHECK(std::equal(live.begin() + 6820, live.end(), original.begin() + 6820));
    auto restore = sandloader::stage_weather(live.data(), {gpu[0].data(), gpu[1].data(), gpu[2].data()}, manager.data(),
                                             &descriptor, after, before, functions, particles);
    for (auto& change : restore) change.commit();
    CHECK(live == original && gpu == old_gpu);
    for (auto it = restore.rbegin(); it != restore.rend(); ++it) it->rollback();
    for (auto it = changes.rbegin(); it != changes.rend(); ++it) it->rollback();
    CHECK(live == original && gpu == old_gpu);
    auto refused = [&] {
        bool failed = false;
        try {
            prepare();
        } catch (...) { failed = true; }
        CHECK(failed && live == original);
    };
    weather_reject = true;
    auto destroys = weather_destroys;
    refused();
    CHECK(weather_destroys == destroys + 1);
    weather_reject = false;
    header->wind = 42;
    refused();
    *header = *reinterpret_cast<const sandloader::WeatherGpuHeader*>(old_gpu[0].data() + 48);
    weather_types[0].name = string("OTHER");
    refused();
    weather_types[0].name = string("RAIN");
    std::string long_name(64, 'x');
    weather_types[0].timecycle = string(long_name.c_str());
    refused();
    weather_types[0].timecycle = string("common:/w_rain");
    weather_types[0].timecycle.capacity = weather_types[0].timecycle.count;
    refused();
    weather_types[0].timecycle = string("common:/w_rain");
    weather_new_resource = true;
    refused();
    weather_new_resource = false;
    weather_gpu[0].render = string("common:/rain_render");
    changes = prepare();
    *reinterpret_cast<unsigned*>(live.data() + 6792) = 101;
    bool failed = false;
    try {
        changes.front().commit();
    } catch (...) { failed = true; }
    CHECK(failed && header->wind == 0.35f);
}
void particle_construct(void* object) {
    std::memset(object, 0, object_size);
    *static_cast<std::uintptr_t*>(object) = 0x1234;
    for (const auto& field : sandloader::particle_fields(object_size))
        if (field.kind == sandloader::ParticleField::Float)
            for (unsigned offset = 0; offset < field.size; offset += 4)
                *reinterpret_cast<float*>(static_cast<std::uint8_t*>(object) + field.offset + offset) = 1;
}
bool particle_bad = false, particle_nonfinite = false;
bool particle_parse(void*, const char* path, const char*, void*, void* object, bool root, void* options) {
    SanitizeOnReturn sanitize{path};
    CHECK(root && !options);
    auto text = memory_contents(path);
    CHECK(text == "before" || text == "after" || text == "default");
    auto offset = object_size == 112 ? 16 : 32;
    if (text != "default")
        *reinterpret_cast<float*>(static_cast<std::uint8_t*>(object) + offset) =
            particle_nonfinite ? std::numeric_limits<float>::infinity()
            : text == "after"  ? 4.0f
                               : 2.0f;
    return !particle_bad;
}
void particle_changes() {
    int manager = 0, descriptor = 0;
    for (auto size : {112u, 224u}) {
        object_size = size;
        sandloader::Bytes live(size, 0xa7), before{'b', 'e', 'f', 'o', 'r', 'e'}, after{'a', 'f', 't', 'e', 'r'},
            defaults{'d', 'e', 'f', 'a', 'u', 'l', 't'};
        sandloader::Bytes initial(size);
        particle_construct(initial.data());
        for (const auto& field : sandloader::particle_fields(size))
            std::memcpy(live.data() + field.offset, initial.data() + field.offset, field.size);
        *reinterpret_cast<std::uintptr_t*>(live.data()) = 0x1234;
        auto offset = size == 112 ? 16 : 32;
        *reinterpret_cast<float*>(live.data() + offset) = 2;
        auto original = live;
        auto prepare = [&] {
            return sandloader::stage_particle(live.data(), size, &manager, &descriptor, before, after,
                                              particle_construct, particle_parse, 0x1234);
        };
        auto change = prepare();
        CHECK(live == original);
        change.commit();
        CHECK(*reinterpret_cast<float*>(live.data() + offset) == 4);
        for (unsigned i = 0; i < size; ++i) {
            bool serialized = false;
            for (const auto& field : sandloader::particle_fields(size))
                serialized |= i >= field.offset && i < field.offset + field.size;
            if (!serialized) CHECK(live[i] == original[i]);  // Borrowed textures, runtime fields and padding survive.
        }
        auto reset = sandloader::stage_particle(live.data(), size, &manager, &descriptor, after, defaults,
                                                particle_construct, particle_parse, 0x1234);
        reset.commit();
        CHECK(*reinterpret_cast<float*>(live.data() + offset) == 1);
        reset.rollback();
        change.rollback();
        CHECK(live == original);
        auto refused = [&] {
            bool failed = false;
            try {
                prepare();
            } catch (...) { failed = true; }
            CHECK(failed);
        };
        particle_bad = true;
        refused();
        particle_bad = false;
        CHECK(live == original);
        particle_nonfinite = true;
        refused();
        particle_nonfinite = false;
        *reinterpret_cast<float*>(live.data() + offset) = 42;
        refused();
        live = original;
        *reinterpret_cast<std::uintptr_t*>(live.data()) = 0;
        refused();
        live = original;
        change = prepare();
        live[8] ^= 1;
        bool failed = false;
        try {
            change.commit();
        } catch (...) { failed = true; }
        CHECK(failed);
        live = original;
    }
}
unsigned cloud_key_allocations = 0;
void cloud_curve_destroy(void* object) {
    auto& curve = *static_cast<sandloader::CloudCurve*>(object);
    if (curve.keys) {
        delete[] curve.keys;
        --cloud_key_allocations;
    }
    curve.keys = nullptr;
    curve.count = curve.capacity = 0;
}
void cloud_curve_add(void* object, const float* time, const float* value) {
    auto& curve = *static_cast<sandloader::CloudCurve*>(object);
    unsigned index = 0;
    while (index < curve.count && curve.keys[index].time[0] < *time) ++index;
    if (index == curve.count || curve.keys[index].time[0] != *time) {
        auto keys = new sandloader::CloudKey[curve.count + 1]{};
        std::copy_n(curve.keys, index, keys);
        std::copy_n(curve.keys + index, curve.count - index, keys + index + 1);
        auto count = curve.count;
        cloud_curve_destroy(&curve);
        curve.keys = keys;
        curve.count = curve.capacity = count + 1;
        ++cloud_key_allocations;
    }
    curve.keys[index].time[0] = *time;
    std::copy_n(value, 4, curve.keys[index].value.begin());
    for (unsigned i = 1; i < curve.count; ++i)
        curve.keys[i].time[1] = 1.0f / (curve.keys[i].time[0] - curve.keys[i - 1].time[0]);
}
void cloud_curve_construct(void* object) {
    std::memset(object, 0, sizeof(sandloader::CloudCurve));
    const float zero[4]{};
    cloud_curve_add(object, zero, zero);
}
void cloud_curve_copy(void* target, void* source) {
    auto& curve = *static_cast<sandloader::CloudCurve*>(source);
    cloud_curve_destroy(target);
    for (unsigned i = 0; i < curve.count; ++i)
        cloud_curve_add(target, curve.keys[i].time.data(), curve.keys[i].value.data());
}
void cloud_curve_changes() {
    sandloader::CloudCurve curve{};
    cloud_curve_construct(&curve);
    sandloader::CloudCurveFunctions functions{cloud_curve_construct, cloud_curve_destroy, cloud_curve_add,
                                              cloud_curve_copy};
    std::array<float, 4> first{0, 2, 4, 6}, last{10, 12, 14, 16};
    float a = 0, b = 10;
    cloud_curve_add(&curve, &a, first.data());
    cloud_curve_add(&curve, &b, last.data());
    std::array<float, 3> times{0, 5, 10};
    sandloader::resample_cloud_curve(&curve, curve, times, functions);
    CHECK(curve.count == 4 && curve.keys[1].time[0] == 5 && curve.keys[1].value[0] == 5);
    CHECK(curve.keys[3].time[0] == 24 && curve.keys[3].value == first);
    CHECK(cloud_key_allocations == 1);
    cloud_curve_destroy(&curve);
    cloud_curve_construct(&curve);
    sandloader::resample_cloud_curve(&curve, curve, times, functions);
    CHECK((curve.keys[0].value == std::array<float, 4>{1, 1, 1, 1}));
    CHECK(curve.keys[3].value == curve.keys[0].value);
    curve.keys[1].time[0] = -1;
    bool refused = false;
    try {
        sandloader::resample_cloud_curve(&curve, curve, times, functions);
    } catch (...) { refused = true; }
    CHECK(refused && cloud_key_allocations == 1);
    cloud_curve_destroy(&curve);
    CHECK(cloud_key_allocations == 0);
}
unsigned cloud_objects = 0, cloud_nodes = 0, cloud_buckets = 0, cloud_times = 0;
unsigned cloud_test_hats = 1;
bool cloud_allocation_failure = false;
void cloud_settings_construct(void* pointer) {
    auto& object = *static_cast<sandloader::CloudSettingsObject*>(pointer);
    object = {};
    object.vtable = reinterpret_cast<void*>(0x41);
    object.list.vtable = reinterpret_cast<void*>(0x42);
    auto count = static_cast<std::uint16_t>(cloud_test_hats + 1);
    object.list.probability = {new std::int32_t[count], count, count};
    std::fill_n(object.list.probability.data, count, 1);
    object.list.words = static_cast<std::uint16_t>((count + 31) / 32);
    object.list.bit_count = count;
    object.list.bits = new std::uint32_t[object.list.words]{};
    ++cloud_objects;
    for (auto& curve : object.curves) cloud_curve_construct(&curve);
}
void cloud_settings_destroy(void* pointer) {
    auto& object = *static_cast<sandloader::CloudSettingsObject*>(pointer);
    for (auto& curve : object.curves) cloud_curve_destroy(&curve);
    if (object.list.probability.data) {
        delete[] object.list.probability.data;
        --cloud_objects;
    }
    delete[] object.list.bits;
    object = {};
}
void cloud_map_construct(void* pointer) { *static_cast<sandloader::CloudMap*>(pointer) = {}; }
void cloud_map_destroy(void* pointer) {
    auto& map = *static_cast<sandloader::CloudMap*>(pointer);
    for (unsigned i = 0; i < map.bucket_count; ++i) {
        auto node = map.buckets[i];
        while (node) {
            auto next = node->next;
            cloud_settings_destroy(&node->settings);
            delete node;
            --cloud_nodes;
            node = next;
        }
    }
    if (map.buckets) {
        delete[] map.buckets;
        --cloud_buckets;
    }
    if (map.times.data) {
        delete[] reinterpret_cast<std::uint8_t*>(map.times.data);
        --cloud_times;
    }
    map = {};
}
void* cloud_allocate(std::size_t size, std::size_t) {
    if (cloud_allocation_failure) return nullptr;
    ++cloud_times;
    return new std::uint8_t[size];
}
void* cloud_insert(void* table, const std::uint32_t* hash, void* pointer) {
    auto& map = *reinterpret_cast<sandloader::CloudMap*>(static_cast<std::uint8_t*>(table) - 8);
    const auto& source = *static_cast<const sandloader::CloudSettingsObject*>(pointer);
    if (!map.buckets) {
        map.buckets = new sandloader::CloudNode*[1]{};
        map.bucket_count = 1;
        ++cloud_buckets;
    }
    auto node = new sandloader::CloudNode{};
    ++cloud_nodes;
    cloud_settings_construct(&node->settings);
    std::copy_n(source.list.probability.data, source.list.probability.count, node->settings.list.probability.data);
    std::copy_n(source.list.bits, source.list.words, node->settings.list.bits);
    for (unsigned i = 0; i < 11; ++i)
        cloud_curve_copy(&node->settings.curves[i], const_cast<sandloader::CloudCurve*>(&source.curves[i]));
    node->hash = *hash;
    node->next = map.buckets[0];
    map.buckets[0] = node;
    ++map.count;
    return node;
}
TimeNode* cloud_old_root = nullptr;
TimeNode* cloud_next_root = nullptr;
void* load_cloud_tree(void*, const char* path, const char*, void*) {
    SanitizeOnReturn sanitize{path};
    time_root = memory_contents(path).starts_with("old") ? cloud_old_root : cloud_next_root;
    ++time_trees;
    return &time_root;
}
void cloud_binary_arrays() {
    TimeNode node;
    node.attributes["content"] = "float_array";
    std::array<float, 3> floats{0, 4, 5};
    node.text = reinterpret_cast<const char*>(floats.data());
    node.length = node.capacity = sizeof(floats);
    sandloader::XmlParser parser{load_time,  destroy_time, release_time,  time_attribute,
                                 time_child, time_hash,    attribute_text};
    int manager = 0;
    const sandloader::Bytes source{'<', 'S', 'e', 't', 't', 'i', 'n', 'g', 's', '/', '>'};
    sandloader::XmlTree tree(&manager, source, parser);
    auto values = [&] { return sandloader::cloud_numbers<float>(tree, &node, 128, 3); };
    CHECK(values() == std::vector<float>({0, 4, 5}));
    auto refuse = [&] {
        bool rejected = false;
        try {
            values();
        } catch (...) { rejected = true; }
        CHECK(rejected);
    };
    floats[1] = std::numeric_limits<float>::infinity();
    refuse();
    floats[1] = 4;
    node.length = 11;
    refuse();
    node.length = 16;
    node.capacity = 16;
    refuse();
    node.length = 12;
    node.capacity = 8;
    refuse();
    node.capacity = 12;
    node.attributes["content"] = "int_array";
    refuse();
    std::array<std::int32_t, 3> ints{0, INT32_MAX, -1};
    node.text = reinterpret_cast<const char*>(ints.data());
    CHECK(sandloader::cloud_numbers<std::int64_t>(tree, &node, 128, 3) ==
          std::vector<std::int64_t>({0, INT32_MAX, -1}));
    node.attributes["content"] = "unknown";
    refuse();
    node.attributes.clear();
    node.text = "0 4 5";
    node.length = node.capacity = 6;
    CHECK(values() == std::vector<float>({0, 4, 5}));
}
void cloud_map_changes() {
    auto text = [](TimeNode& node, const char* value) {
        node.text = value;
        node.length = static_cast<std::uint32_t>(std::strlen(value) + 1);
    };
    TimeNode old_root, next_root, old_times, next_times, old_items, next_items, first, second, name, other_name,
        settings, list, probability, bits, curve, data, count, entries;
    text(old_times, "0 5 10");
    text(next_times, "0 8 10");
    text(name, "GLOBAL");
    text(other_name, "URBAN");
    text(probability, "1 2");
    text(bits, "0x00000003");
    bits.attributes["bits"] = "2";
    list.children = {{"mProbability", &probability}, {"mBits", &bits}};
    text(entries, "0 0 2 4 6  10 10 12 14 16");
    count.attributes["value"] = "2";
    data.children = {{"numKeyEntries", &count}, {"keyEntryData", &entries}};
    curve.children = {{"keyData", &data}};
    settings.children = {{"CloudList", &list}, {"CloudColor", &curve}};
    first.children = {{"Name", &name}, {"Settings", &settings}};
    second.children = {{"Name", &other_name}, {"Settings", &settings}};
    old_items.children = {{"Item", &first}};
    next_items.children = {{"Item", &first}, {"Item", &second}};
    old_root.children = {{"KeyframeTimes", &old_times}, {"SettingsMap", &old_items}};
    next_root.children = {{"KeyframeTimes", &next_times}, {"SettingsMap", &next_items}};
    cloud_old_root = &old_root;
    cloud_next_root = &next_root;
    sandloader::XmlParser parser{load_cloud_tree, destroy_time, release_time,  time_attribute,
                                 time_child,      time_hash,    attribute_text};
    sandloader::CloudMapFunctions functions{
        cloud_map_construct,
        cloud_map_destroy,
        cloud_settings_construct,
        cloud_settings_destroy,
        cloud_allocate,
        cloud_insert,
        {cloud_curve_construct, cloud_curve_destroy, cloud_curve_add, cloud_curve_copy}};
    int manager = 0;
    sandloader::Bytes old{'o', 'l', 'd'}, next{'n', 'e', 'w'};
    old.resize(1024, ' ');
    next.resize(1024, ' ');
    sandloader::CloudMap live{};
    cloud_map_construct(&live);
    sandloader::populate_cloud_map(live, 1, &manager, old, parser, functions);
    auto baseline = sandloader::cloud_snapshot(live, 1);
    auto prepare = [&] { return sandloader::stage_cloud_keyframes(&live, 1, &manager, old, next, parser, functions); };
    {
        auto change = prepare();
        CHECK(sandloader::cloud_snapshot(live, 1) == baseline && live.count == 1 && live.times.data[1] == 5);
        auto previous = live.buckets[0];
        change->commit();
        CHECK(live.count == 2 && live.times.data[1] == 8 && previous->settings.curves[0].keys[1].value[0] == 5);
        CHECK(live.buckets[0]->settings.curves[0].keys[1].value[0] == 8);
        auto reverse = sandloader::stage_cloud_keyframes(&live, 1, &manager, next, old, parser, functions);
        reverse->commit();
        CHECK(sandloader::cloud_snapshot(live, 1) == baseline);
        reverse->rollback();
        change->rollback();
        CHECK(live.buckets[0] == previous);
    }
    CHECK(cloud_nodes == 1 && cloud_objects == 1 && cloud_buckets == 1 && cloud_times == 1 &&
          cloud_key_allocations == 11 && !time_trees);
    auto refused = [&] {
        bool failed = false;
        try {
            prepare();
        } catch (...) { failed = true; }
        CHECK(failed && sandloader::cloud_snapshot(live, 1) == baseline && !time_trees);
    };
    text(next_times, "0 10 8");
    refused();
    text(next_times, "0 8 10");
    count.attributes["value"] = "3";
    refused();
    count.attributes["value"] = "2";
    text(probability, "2147483647 1");
    refused();
    text(probability, "1 2");
    text(bits, "0x00000004");
    refused();
    text(bits, "0x00000003");
    cloud_allocation_failure = true;
    refused();
    cloud_allocation_failure = false;
    CHECK(cloud_nodes == 1 && cloud_key_allocations == 11);
    {
        auto change = prepare();
        change->commit();
    }  // Old nodes retire only when the change is released.
    CHECK(cloud_nodes == 2 && cloud_key_allocations == 22);
    cloud_map_destroy(&live);
    CHECK(!cloud_nodes && !cloud_objects && !cloud_buckets && !cloud_times && !cloud_key_allocations);
}
struct CloudFixtureNode {
    TimeNode node;
    std::string text;
    std::vector<std::unique_ptr<CloudFixtureNode>> children;
    explicit CloudFixtureNode(const nlohmann::json& source) {
        text = source.at("text").get<std::string>();
        node.text = text.c_str();
        node.length = static_cast<std::uint32_t>(text.size() + 1);
        node.attributes = source.at("attributes").get<std::map<std::string, std::string>>();
        if (auto content = node.attributes.find("content"); content != node.attributes.end()) {
            std::istringstream input(text);
            std::string token, encoded;
            while (input >> token) {
                std::uint32_t word = 0;
                if (content->second == "float_array") {
                    float value = std::stof(token);
                    std::memcpy(&word, &value, 4);
                } else {
                    CHECK(content->second == "int_array");
                    word = static_cast<std::uint32_t>(std::stoll(token, nullptr, 0));
                }
                encoded.append(reinterpret_cast<const char*>(&word), 4);
            }
            text = std::move(encoded);
            node.text = text.data();
            node.length = static_cast<std::uint32_t>(text.size());
            node.capacity = node.length;
        }
        for (const auto& child : source.at("children")) {
            children.push_back(std::make_unique<CloudFixtureNode>(child));
            node.children.emplace_back(child.at("name").get<std::string>(), &children.back()->node);
        }
    }
};
std::map<std::string, std::uint32_t> cloud_fixture_names;
std::uint32_t cloud_fixture_hash(unsigned, const char* name) { return cloud_fixture_names.at(name); }
void installed_cloud_map(const char* path) {
    std::ifstream input(path);
    auto fixture = nlohmann::json::parse(input);
    cloud_fixture_names = fixture.at("names").get<std::map<std::string, std::uint32_t>>();
    cloud_test_hats = fixture.at("live").at("hat_count").get<unsigned>();
    CHECK(cloud_test_hats == 20);
    CloudFixtureNode on(fixture.at("trees").at("on")), off(fixture.at("trees").at("off"));
    cloud_old_root = &on.node;
    cloud_next_root = &off.node;
    sandloader::XmlParser parser{load_cloud_tree, destroy_time,       release_time,  time_attribute,
                                 time_child,      cloud_fixture_hash, attribute_text};
    sandloader::CloudMapFunctions functions{
        cloud_map_construct,
        cloud_map_destroy,
        cloud_settings_construct,
        cloud_settings_destroy,
        cloud_allocate,
        cloud_insert,
        {cloud_curve_construct, cloud_curve_destroy, cloud_curve_add, cloud_curve_copy}};
    sandloader::Bytes current{'o', 'l', 'd'}, next{'n', 'e', 'w'};
    current.resize(1024 * 1024, ' ');
    next.resize(1024 * 1024, ' ');
    int manager = 0;
    sandloader::CloudMap live{};
    sandloader::populate_cloud_map(live, 20, &manager, current, parser, functions);
    const auto& captured = fixture.at("live");
    CHECK(live.count == captured.at("entries").size());
    CHECK(std::vector<float>(live.times.data, live.times.data + live.times.count) ==
          captured.at("times").get<std::vector<float>>());
    for (auto node = live.buckets[0]; node; node = node->next) {
        auto observed =
            std::find_if(captured.at("entries").begin(), captured.at("entries").end(), [&](const auto& entry) {
                return entry.at("hash").template get<std::uint32_t>() == node->hash;
            });
        CHECK(observed != captured.at("entries").end());
        auto& list = node->settings.list;
        CHECK(std::vector<std::int32_t>(list.probability.data, list.probability.data + list.probability.count) ==
              observed->at("probability").get<std::vector<std::int32_t>>());
        CHECK(std::vector<std::uint32_t>(list.bits, list.bits + list.words) ==
              observed->at("bits").get<std::vector<std::uint32_t>>());
        for (unsigned i = 0; i < 11; ++i) {
            const auto& curve = node->settings.curves[i];
            const auto& expected_curve = observed->at("curves").at(i);
            CHECK(curve.count == expected_curve.size());
            for (unsigned j = 0; j < curve.count; ++j) {
                CHECK(curve.keys[j].time[0] == expected_curve[j][0].get<float>());
                for (unsigned lane = 0; lane < 4; ++lane)
                    CHECK(curve.keys[j].value[lane] == expected_curve[j][lane + 1].get<float>());
            }
        }
    }
    auto original = sandloader::cloud_snapshot(live, 20);
    for (unsigned round = 0; round < 3; ++round) {
        {
            auto change = sandloader::stage_cloud_keyframes(&live, 20, &manager, current, next, parser, functions);
            change->commit();
        }
        CHECK(live.count == 8 && live.times.data[5] == 10);
        {
            auto change = sandloader::stage_cloud_keyframes(&live, 20, &manager, next, current, parser, functions);
            change->commit();
        }
        CHECK(live.count == 16 && live.times.data[5] == 8 && sandloader::cloud_snapshot(live, 20) == original);
    }
    cloud_map_destroy(&live);
    CHECK(!cloud_nodes && !cloud_objects && !cloud_buckets && !cloud_times && !cloud_key_allocations);
    std::cout << "Installed cloud map matches all 176 live curves and selection lists; 16/8 entries round-trip with "
                 "their own time grids\n";
}
unsigned hat_arrays = 0, hat_layer_arrays = 0;
bool hat_parse_failure = false;
void hats_construct(void* pointer) {
    auto bytes = static_cast<std::uint8_t*>(pointer);
    std::fill_n(bytes, 2112, 0x33);
    *reinterpret_cast<sandloader::WeatherArray<sandloader::CloudHatBytes>*>(bytes + 40) = {};
}
void hats_destroy(void* pointer) {
    auto& hats = sandloader::cloud_hat_array(pointer);
    if (!hats.data) return;
    for (auto& hat : std::span(hats.data, hats.capacity)) {
        auto& layers = sandloader::cloud_layer_array(hat);
        if (layers.data) {
            delete[] layers.data;
            --hat_layer_arrays;
        }
    }
    delete[] hats.data;
    --hat_arrays;
    hats = {};
}
bool hats_parse(void*, const char* path, const char*, void*, void* pointer, bool root, void* options) {
    SanitizeOnReturn sanitize{path};
    CHECK(root && !options);
    auto bytes = static_cast<std::uint8_t*>(pointer);
    bool next = memory_contents(path) == "next";
    hats_destroy(pointer);
    auto& array = sandloader::cloud_hat_array(pointer);
    array = {new sandloader::CloudHatBytes[1]{}, 1, 1};
    ++hat_arrays;
    auto& hat = array.data[0];
    std::strcpy(reinterpret_cast<char*>(hat.data() + 64), "Cloudy");
    auto& layers = sandloader::cloud_layer_array(hat);
    auto count = static_cast<std::uint16_t>(next ? 2 : 1);
    layers = {new sandloader::CloudLayerBytes[count]{}, count, count};
    ++hat_layer_arrays;
    for (unsigned i = 0; i < count; ++i) {
        *reinterpret_cast<std::uint32_t*>(layers.data[i].data() + 8) = i + 1;
        *reinterpret_cast<std::int32_t*>(layers.data[i].data() + 60) = -1;
    }
    for (unsigned offset : {16u, 20u, 24u, 32u, 56u}) *reinterpret_cast<float*>(bytes + offset) = next ? 2.0f : 1.0f;
    return !hat_parse_failure;
}
void cloud_hat_changes() {
    sandloader::Bytes live(2112);
    hats_construct(live.data());
    int manager = 0, descriptor = 0;
    sandloader::Bytes current{'o', 'l', 'd'}, next{'n', 'e', 'x', 't'};
    sandloader::MemoryFile path(current, "xml");
    hats_parse(&manager, path.c_str(), "", &descriptor, live.data(), true, nullptr);
    auto snapshot = sandloader::cloud_hat_snapshot(live.data());
    auto state = live;
    auto prepare = [&] {
        return sandloader::stage_cloud_hats(live.data(), &manager, &descriptor, current, next, hats_construct,
                                            hats_destroy, hats_parse);
    };
    auto& hat = sandloader::cloud_hat_array(live.data()).data[0];
    auto& layer = sandloader::cloud_layer_array(hat).data[0];
    auto refused = [&] {
        bool failed = false;
        try {
            prepare();
        } catch (...) { failed = true; }
        CHECK(failed && hat_arrays == 1 && hat_layer_arrays == 1);
    };
    for (unsigned offset : {153u, 154u, 155u, 160u}) {
        hat[offset] = 1;
        refused();
        hat[offset] = 0;
    }
    for (unsigned offset : {56u, 57u, 58u, 77u, 120u, 121u}) {
        layer[offset] = 1;
        refused();
        layer[offset] = 0;
    }
    *reinterpret_cast<std::int32_t*>(layer.data() + 60) = 12;
    refused();
    *reinterpret_cast<std::int32_t*>(layer.data() + 60) = -1;
    hat_parse_failure = true;
    refused();
    hat_parse_failure = false;
    *reinterpret_cast<float*>(live.data() + 56) = 77;
    refused();
    *reinterpret_cast<float*>(live.data() + 56) = 1;
    {
        auto change = prepare();
        CHECK(hat_arrays == 2 && hat_layer_arrays == 2);
        auto old = sandloader::cloud_hat_array(live.data()).data;
        live[1856] = 0x79;  // Script demand may change without touching XML metadata.
        change->commit();
        CHECK(sandloader::cloud_layer_array(sandloader::cloud_hat_array(live.data()).data[0]).count == 2);
        CHECK(sandloader::cloud_layer_array(old[0]).count == 1 && live[1856] == 0x79);
        for (unsigned i = 0; i < 2112; ++i) {
            bool selected = false;
            for (const auto& [offset, length] : sandloader::cloud_manager_fields)
                selected |= i >= offset && i < offset + length;
            if (!selected && i != 1856) CHECK(live[i] == state[i]);
        }
        change->rollback();
        CHECK(sandloader::cloud_hat_array(live.data()).data == old &&
              sandloader::cloud_hat_snapshot(live.data()) == snapshot);
        *reinterpret_cast<float*>(live.data() + 32) = 99;
        bool failed = false;
        try {
            change->commit();
        } catch (...) { failed = true; }
        CHECK(failed && sandloader::cloud_hat_array(live.data()).data == old &&
              *reinterpret_cast<float*>(live.data() + 16) == 1);
        *reinterpret_cast<float*>(live.data() + 32) = 1;
        change->commit();
    }
    CHECK(hat_arrays == 1 && hat_layer_arrays == 1);
    {
        auto change = sandloader::stage_cloud_hats(live.data(), &manager, &descriptor, next, current, hats_construct,
                                                   hats_destroy, hats_parse);
        change->commit();
    }
    CHECK(sandloader::cloud_hat_snapshot(live.data()) == snapshot && live[1856] == 0x79);
    for (const auto& fields :
         std::vector<std::vector<std::pair<std::size_t, std::size_t>>>{{{2110, 4}}, {{16, 12}, {20, 4}}, {{16, 0}}}) {
        bool rejected = false;
        try {
            sandloader::NativeOwnedChange invalid(live.data(), 2112, hats_construct, hats_destroy, fields);
        } catch (...) { rejected = true; }
        CHECK(rejected && hat_arrays == 1 && hat_layer_arrays == 1);
    }
    hats_destroy(live.data());
    CHECK(!hat_arrays && !hat_layer_arrays);
}
int main(int argc, char** argv) {
    try {
        sandloader::Bytes xml{'<', 'S', 'e', 't', 't', 'i', 'n', 'g', 's', '/', '>'};
        int manager = 0, descriptor = 0;
        for (auto size : {28u, 52u, 80u}) {
            object_size = size;
            sandloader::Bytes live(size, 7);
            auto change =
                sandloader::stage_scalar(live.data(), size, &manager, &descriptor, xml, construct, initialize, parse);
            CHECK(live == sandloader::Bytes(size, 7) && change.before == live && change.after[0] == 1);
            CHECK(change.after[1] == 9);
            CHECK(std::all_of(change.after.begin() + 2, change.after.end(), [](auto value) { return value == 5; }));
            change.commit();
            CHECK(change.applied && live == change.after);
            change.rollback();
            CHECK(!change.applied && live == change.before);
            change.rollback();
            CHECK(live == change.before);
            live[0] = 55;
            bool rejected = false;
            try {
                change.commit();
            } catch (...) { rejected = true; }
            CHECK(rejected && live[0] == 55);
            live = change.before;
            change.commit();
            live[0] = 66;
            rejected = false;
            try {
                change.rollback();
            } catch (...) { rejected = true; }
            CHECK(rejected && live[0] == 66);
            live = change.after;
            change.rollback();
            reject = true;
            rejected = false;
            try {
                sandloader::stage_scalar(live.data(), size, &manager, &descriptor, xml, construct, initialize, parse);
            } catch (...) { rejected = true; }
            CHECK(rejected && live == change.before);
            reject = false;
        }
        auto before_initializations = initializations, before_parses = parses;
        sandloader::Bytes live(28, 7);
        for (const auto& bytes :
             std::vector<sandloader::Bytes>{{}, {'x', 0}, {sandloader::Bytes(1024 * 1024 + 1, 'x')}}) {
            bool rejected = false;
            try {
                sandloader::stage_scalar(live.data(), 28, &manager, &descriptor, bytes, construct, initialize, parse);
            } catch (...) { rejected = true; }
            CHECK(rejected && live == sandloader::Bytes(28, 7));
        }
        CHECK(initializations == before_initializations && parses == before_parses);
        object_size = 28;
        auto no_metadata_init =
            sandloader::stage_scalar(live.data(), 28, &manager, &descriptor, xml, construct, nullptr, parse);
        CHECK(no_metadata_init.after[0] == 1 && no_metadata_init.after[1] == 5);
        auto water =
            sandloader::stage_scalar(live.data(), 28, &manager, &descriptor, xml, construct, initialize, parse);
        std::uint32_t region = 1;
        water.water_region = &region;
        water.expected_region = 0;
        bool rejected = false;
        try {
            water.commit();
        } catch (...) { rejected = true; }
        CHECK(rejected && live == water.before);
        region = 0;
        water.commit();
        region = 1;
        rejected = false;
        try {
            water.rollback();
        } catch (...) { rejected = true; }
        CHECK(rejected && live == water.after);
        region = 0;
        water.rollback();
        CHECK(live == water.before);
        owned_changes(xml);
        switch_changes(xml);
        cycle_changes(xml);
        fire_changes();
        datafile_order();
        typed_attributes(xml);
        time_changes(xml);
        modifier_parsing();
        weather_changes();
        particle_changes();
        cloud_curve_changes();
        cloud_map_changes();
        cloud_binary_arrays();
        cloud_hat_changes();
        CHECK(std::string(xml.begin(), xml.end()) == "<Settings/>");
        if (argc > 1) installed_cloud_map(argv[1]);
        std::cout << "Native scalar and allocated XML staging, ownership transfer and rollback tests passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
