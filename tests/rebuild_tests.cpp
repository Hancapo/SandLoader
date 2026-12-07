// Packed archives rebuilt for Enhanced (loose_dlc.hpp rebuild_archive, build_patches): OPEN/plain tables at any depth
// and NG tables keyed for another name/size are rebuilt with NG tables keyed for the served name/size; AES and correctly
// keyed NG archives are left alone; every entry is preserved; a failure withholds the archive alone.
#include "fixtures.hpp"
#include "sandloader/build_cache.hpp"
#include "sandloader/crypto.hpp"
#include "sandloader/loose_dlc.hpp"
#include <windows.h>
#include <psapi.h>
#include <cstring>
#include <iostream>
#include <random>

#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(std::string("line ") + std::to_string(__LINE__) + ": " + #x);               \
    } while (false)
namespace fs = sandloader::fs;
using sandloader::Bytes;
using sandloader::EntryKind;
namespace {
constexpr std::string_view pack_archive = "update/x64/dlcpacks/mypack/dlc.rpf";
fs::path fake_bridge;
Bytes text(std::string_view value) { return Bytes(value.begin(), value.end()); }
std::uint32_t u32(std::span<const std::uint8_t> bytes, std::size_t at) {
    std::uint32_t v;
    std::memcpy(&v, bytes.data() + at, 4);
    return v;
}
Bytes resource(std::uint32_t version, std::string_view body, std::uint32_t system = 0x10000123,
               std::uint32_t graphics = 0x20000456) {
    Bytes bytes(16);
    const std::uint32_t header[4]{0x37435352, version, system, graphics};
    std::memcpy(bytes.data(), header, 16);
    bytes.insert(bytes.end(), body.begin(), body.end());
    return bytes;
}
Bytes pattern(std::size_t size, unsigned seed) {
    Bytes bytes(size);
    for (std::size_t i = 0; i < size; ++i) bytes[i] = static_cast<std::uint8_t>(i * 131 + seed * 7 + (i >> 9));
    return bytes;
}
void keys(const fs::path& root) {
    fs::create_directories(root / "SandLoader.keys");
    for (auto name : {"aes.bin", "ng-decrypt.bin", "ng-encrypt.bin"})
        fs::copy_file(fs::current_path() / "crypto-fixtures/SandLoader.keys" / name, root / "SandLoader.keys" / name,
                      fs::copy_options::overwrite_existing);
}
const sandloader::Crypto& crypto() {
    static auto loaded = sandloader::Crypto::load(fs::current_path() / "crypto-fixtures/SandLoader.keys");
    return loaded;
}
std::vector<std::string> capture;
sandloader::Trace tracer() {
    return sandloader::Trace([](std::string_view line) { capture.emplace_back(line); });
}
bool logged(std::string_view needle) {
    return std::any_of(capture.begin(), capture.end(),
                       [&](const auto& line) { return line.find(needle) != std::string::npos; });
}

// ---- archive writer for the fixtures: any table encryption, compressed/flagged binaries, resources, nested bytes ----
enum class Kind { binary, compressed, resource };
struct Item {
    std::string path;
    Kind kind = Kind::binary;
    Bytes bytes;
    std::uint32_t flag = 0;
};
bool encrypted_payload(const sandloader::Entry& e, std::string_view name) {
    return e.kind == EntryKind::resource ? sandloader::lower_ascii(name).ends_with(".ysc") : e.stored && e.encrypted;
}
std::uint64_t key_length(const sandloader::Entry& e) { return e.kind == EntryKind::resource ? e.stored : e.size; }
// key_name/key_shift: key the tables for another name or length than name and the real length.
Bytes archive(const std::vector<Item>& items, std::uint32_t encryption, const std::string& name,
              std::string key_name = {}, std::uint64_t key_shift = 0) {
    struct Folder {
        std::map<std::string, Folder> folders;
        std::map<std::string, const Item*> files;
    };
    Folder top;
    for (const auto& item : items) {
        auto* folder = &top;
        std::size_t start = 0;
        for (auto slash = item.path.find('/'); slash != std::string::npos;
             start = slash + 1, slash = item.path.find('/', start))
            folder = &folder->folders[item.path.substr(start, slash - start)];
        folder->files[item.path.substr(start)] = &item;
    }
    sandloader::Toc toc;
    toc.names = {0};
    toc.encryption = encryption;
    sandloader::Entry root;
    root.kind = EntryKind::directory;
    toc.entries.push_back(root);
    std::vector<std::pair<const Folder*, std::size_t>> queue{{&top, 0}};
    std::vector<std::pair<std::size_t, Bytes>> payloads;
    for (std::size_t next = 0; next < queue.size(); ++next) {
        auto [folder, index] = queue[next];
        std::map<std::string, std::pair<const Folder*, const Item*>> children;
        for (const auto& [n, child] : folder->folders) children[n] = {&child, nullptr};
        for (const auto& [n, item] : folder->files) children[n] = {nullptr, item};
        toc.entries[index].first = static_cast<std::uint32_t>(toc.entries.size());
        toc.entries[index].count = static_cast<std::uint32_t>(children.size());
        for (const auto& [n, child] : children) {
            sandloader::Entry e;
            e.name = static_cast<std::uint32_t>(toc.names.size());
            toc.names.insert(toc.names.end(), n.begin(), n.end());
            toc.names.push_back(0);
            if (child.first) {
                e.kind = EntryKind::directory;
                queue.push_back({child.first, toc.entries.size()});
            } else {
                const auto& item = *child.second;
                Bytes payload = item.bytes;
                if (item.kind == Kind::resource) {
                    e.kind = EntryKind::resource;
                    e.stored = static_cast<std::uint32_t>(payload.size());
                    e.system_flags = u32(payload, 8);
                    e.graphics_flags = u32(payload, 12);
                    // A large resource: the 24-bit field holds the sentinel and header bytes 2, 5, 7 and 14 the size.
                    if (payload.size() >= 0xffffff) {
                        const auto n = static_cast<std::uint32_t>(payload.size());
                        e.stored = 0xffffff;
                        payload[7] = n & 0xff;
                        payload[14] = (n >> 8) & 0xff;
                        payload[5] = (n >> 16) & 0xff;
                        payload[2] = (n >> 24) & 0xff;
                    }
                } else if (item.kind == Kind::compressed) {
                    payload = sandloader::deflate_raw(item.bytes);
                    e.size = static_cast<std::uint32_t>(item.bytes.size());
                    e.stored = static_cast<std::uint32_t>(payload.size());
                    e.encrypted = item.flag;
                } else {
                    e.size = static_cast<std::uint32_t>(payload.size());
                    e.encrypted = item.flag;
                }
                // Encrypted payloads use the archive's table encryption; OPEN archives store them plain.
                if (encryption != sandloader::rpf_open && encryption && encrypted_payload(e, n))
                    crypto().transform(payload, encryption, n, key_length(e), true);
                payloads.push_back({toc.entries.size(), std::move(payload)});
            }
            toc.entries.push_back(e);
        }
    }
    toc.names.resize((toc.names.size() + 15) & ~std::size_t(15));
    Bytes result(static_cast<std::size_t>(sandloader::align_sector(16 + toc.entries.size() * 16 + toc.names.size())));
    for (auto& [index, payload] : payloads) {
        if (payload.empty()) continue;
        toc.entries[index].blocks = static_cast<std::uint32_t>(result.size() / 512);
        result.insert(result.end(), payload.begin(), payload.end());
        result.resize(static_cast<std::size_t>(sandloader::align_sector(result.size())));
    }
    toc.source_name = key_name.empty() ? name : key_name;
    toc.source_length = result.size() + key_shift;
    auto header = sandloader::encode_toc(toc, &crypto());
    std::copy(header.begin(), header.end(), result.begin());
    return result;
}

// ---- comparison: the rebuilt archive holds the same entries with the same logical content -----------------------
Bytes content(sandloader::ArchiveFile& file, const sandloader::Toc& toc, std::size_t index, std::uint64_t base) {
    const auto& e = toc.entries[index];
    auto name = toc.name(index);
    auto length =
        e.kind == EntryKind::resource ? sandloader::stored_length(e, file.read(base + e.offset(), 16)) : e.length();
    auto bytes = length ? file.read(base + e.offset(), static_cast<std::size_t>(length)) : Bytes{};
    if (toc.encryption != sandloader::rpf_open && toc.encryption && encrypted_payload(e, name))
        crypto().transform(bytes, toc.encryption, name, key_length(e), false);
    if (e.kind == EntryKind::binary && e.stored) bytes = sandloader::inflate_raw(bytes, e.size);
    return bytes;
}
bool nested(sandloader::ArchiveFile& file, const sandloader::Toc& toc, std::size_t i, std::uint64_t base) {
    const auto& e = toc.entries[i];
    return e.kind == EntryKind::binary && !e.stored && e.size >= 16 &&
           sandloader::lower_ascii(toc.name(i)).ends_with(".rpf") &&
           u32(file.read(base + e.offset(), 4), 0) == sandloader::rpf_magic;
}
struct Counts {
    std::size_t archives = 0, entries = 0, files = 0;
};
// Original tables are read with their own key (key_name/key_length); the rebuilt ones must be NG for name/length.
void same(sandloader::ArchiveFile& original, std::uint64_t obase, const std::string& key_name, std::uint64_t key_len,
          sandloader::ArchiveFile& rebuilt, std::uint64_t rbase, const std::string& name, std::uint64_t length,
          Counts& counts, const std::map<std::string, Bytes>& converted = {}, const std::string& prefix = {}) {
    auto a = sandloader::read_toc(original, obase, &crypto(), key_name, key_len);
    auto b = sandloader::read_toc(rebuilt, rbase, &crypto(), name, length);
    CHECK(b.encryption == sandloader::rpf_ng);
    CHECK(a.entries.size() == b.entries.size() && b.names.size() >= a.names.size() &&
          std::equal(a.names.begin(), a.names.end(), b.names.begin()));
    ++counts.archives;
    counts.entries += a.entries.size();
    for (std::size_t i = 0; i < a.entries.size(); ++i) {
        const auto& x = a.entries[i];
        const auto& y = b.entries[i];
        CHECK(x.kind == y.kind && x.name == y.name);
        if (x.kind == EntryKind::directory) {
            CHECK(x.first == y.first && x.count == y.count);
            continue;
        }
        auto path = prefix + a.paths()[i];
        if (nested(original, a, i, obase)) {
            CHECK(nested(rebuilt, b, i, rbase) && y.offset() + y.size <= length && !y.stored);
            same(original, obase + x.offset(), a.name(i), x.size, rebuilt, rbase + y.offset(), b.name(i), y.size,
                 counts, converted, path + "/");
            continue;
        }
        ++counts.files;
        auto expected = content(original, a, i, obase);
        if (auto found = converted.find(path); found != converted.end())
            expected = found->second;
        else {
            CHECK(x.stored == y.stored && x.size == y.size && x.encrypted == y.encrypted);
            CHECK(x.system_flags == y.system_flags && x.graphics_flags == y.graphics_flags);
        }
        CHECK(content(rebuilt, b, i, rbase) == expected);
        // An NG source's payload bytes are kept exactly (their keys do not depend on the archive).
        if (a.encryption == sandloader::rpf_ng && !converted.contains(path) && x.length())
            CHECK(original.read(obase + x.offset(), static_cast<std::size_t>(x.length())) ==
                  rebuilt.read(rbase + y.offset(), static_cast<std::size_t>(y.length())));
    }
}
Counts verify(const fs::path& source, const std::string& key_name, std::uint64_t key_shift, const fs::path& output,
              const std::map<std::string, Bytes>& converted = {}) {
    sandloader::ArchiveFile a(source), b(output);
    CHECK(output.filename() == "dlc.rpf" && b.size() % 512 == 0);
    bool plain = true;
    try {
        sandloader::read_toc(b, 0);
    } catch (const std::exception&) { plain = false; }
    CHECK(!plain);
    Counts counts;
    same(a, 0, key_name, a.size() + key_shift, b, 0, "dlc.rpf", b.size(), counts, converted);
    return counts;
}

// ---- game folders -----------------------------------------------------------------------------------------------
void stock_game(const fs::path& root) {
    std::error_code ignored;
    fs::remove_all(root, ignored);
    keys(root);
    write_file(root / "update/update.rpf",
               update_fixture("<Paths>\n</Paths>", "<PoolName>FragmentStore</PoolName><PoolSize value=\"1\"/>"));
}
std::string dlclist(const fs::path& root, const sandloader::BuildResult& result) {
    auto update = std::find_if(result.patches.begin(), result.patches.end(),
                               [](const auto& p) { return p.path == "update/update.rpf"; });
    CHECK(update != result.patches.end());
    write_file(root / "observed-update.rpf", materialize(sandloader::read_loose(root / "update/update.rpf"), *update));
    sandloader::ArchiveFile file(root / "observed-update.rpf");
    auto toc = sandloader::read_toc(file, 0);
    auto bytes = sandloader::read_binary(file, toc, *toc.find("common/data/dlclist.xml"));
    return {bytes.begin(), bytes.end()};
}
// Loose-file mode (no mod.json), so Enhanced composition needs no rpf.cache; its missing-cache diagnostic is expected.
sandloader::BuildResult build(const fs::path& root, bool enhanced, const sandloader::BuildCacheOptions& options,
                              const fs::path& module = {}) {
    capture.clear();
    auto result =
        sandloader::build_patches(root, sandloader::discover(root / "SandLoader/mods"),
                                  module.empty() ? root / "module" : module, enhanced, tracer(), {}, &options);
    for (const auto& line : result.diagnostics)
        if (line.find("rpf.cache") == std::string::npos && line.find("cached TOC missing") == std::string::npos)
            throw std::runtime_error("unexpected diagnostic: " + line);
    CHECK(result.failed_archives.empty());
    return result;
}
sandloader::BuildCacheOptions defaults(const fs::path& root) {
    sandloader::BuildCacheOptions options;
    options.directory = root / "buildcache";
    options.convert.library.clear();
    return options;
}

// A realistic OPEN DLC pack: OPEN root and nested archives (two levels, plus a correctly keyed NG one), a compressed
// flagged binary, a plaintext .ysc, resources, an empty file, mixed-case names and an untouched opaque packed file.
std::vector<Item> open_pack() {
    auto deep = archive({{"deep.bin", Kind::binary, text("deep payload")},
                         {"Deep.YSC", Kind::resource, resource(10, std::string(700, 's'))}},
                        sandloader::rpf_open, "inner.rpf");
    auto ng_child = archive(
        {{"ng.meta", Kind::compressed, Bytes(3000, 'n'), 1}, {"ng.ysc", Kind::resource, resource(10, "script")}},
        sandloader::rpf_ng, "ngchild.rpf");
    auto vehicles = archive({{"car.ydr", Kind::resource, resource(159, std::string(900, 'd'))},
                             {"empty.bin", Kind::binary, {}},
                             {"inner.rpf", Kind::binary, deep},
                             {"handling.meta", Kind::compressed, pattern(5000, 3), 1},
                             {"sub/Notes.TXT", Kind::binary, text("mixed case")}},
                            sandloader::rpf_open, "vehicles.rpf");
    return {{"setup2.xml", Kind::binary, text("<SSetupData><deviceName>dlc_mypack</deviceName></SSetupData>")},
            {"content.xml", Kind::binary, text("<CDataFileMgr__ContentsOfDataFileXml/>")},
            {"x64/levels/gta5/vehicles.rpf", Kind::binary, vehicles},
            {"x64/ngchild.rpf", Kind::binary, ng_child},
            {"x64/script.ysc", Kind::resource, resource(10, std::string(1234, 'y'))},
            {"x64/big.dat", Kind::compressed, pattern(70000, 9), 1},
            {"x64/plain.dat", Kind::compressed, pattern(4000, 5), 0},
            {"x64/opaque.rpf", Kind::compressed,
             archive({{"x.bin", Kind::binary, text("x")}}, sandloader::rpf_open, "opaque.rpf")}};
}

void open_archives(const fs::path& root) {
    stock_game(root);
    const auto source = root / "SandLoader/mods" / fs::path(pack_archive);
    const auto input = archive(open_pack(), sandloader::rpf_open, "dlc.rpf");
    write_file(source, input);
    // Inspection names the problem, nested archives included.
    std::size_t archives = 0;
    CHECK(sandloader::rebuild_reason(source, "dlc.rpf", crypto(), &archives) == "OPEN tables" && archives == 3);
    auto result = build(root, true, defaults(root));
    CHECK(result.rebuild_failures.empty() && result.withheld.empty() && result.rebuilt.size() == 1);
    const auto output = result.rebuilt.at(std::string(pack_archive));
    CHECK(output.parent_path().parent_path() == root / "module/SandLoader/cache/rebuilt" &&
          output.parent_path().filename().string().size() == 32);
    CHECK(fs::exists(output.parent_path() / "build.txt"));
    CHECK(logged("SL500 REBUILT archive=update/x64/dlcpacks/mypack/dlc.rpf mod=Loose files reason=OPEN tables: rebuilt "
                 "with NG tables for Enhanced"));
    CHECK(logged("nested_archives=3") && logged("reused=false"));
    // Registration is unchanged; the mod's own file is untouched.
    CHECK(dlclist(root, result).find("dlcpacks:/mypack/") != std::string::npos);
    CHECK(sandloader::read_loose(source) == input);
    auto counts = verify(source, "dlc.rpf", 0, output);
    CHECK(counts.archives == 4 && counts.files == 14);
    // The .ysc members are NG-encrypted (keyed by name and stored size), since the game's script streamer decrypts them.
    sandloader::ArchiveFile file(output);
    auto toc = sandloader::read_toc(file, 0, &crypto(), "dlc.rpf", file.size());
    auto ysc = toc.entries[*toc.find("x64/script.ysc")];
    auto raw = file.read(ysc.offset(), ysc.stored);
    CHECK(raw != resource(10, std::string(1234, 'y')));
    crypto().transform(raw, sandloader::rpf_ng, "script.ysc", ysc.stored, false);
    CHECK(raw == resource(10, std::string(1234, 'y')));
    // So is a compressed flagged binary; an unflagged one stays plain deflate.
    auto plain = toc.entries[*toc.find("x64/plain.dat")];
    CHECK(sandloader::inflate_raw(file.read(plain.offset(), plain.stored), plain.size) == pattern(4000, 5));
    auto flagged = toc.entries[*toc.find("x64/big.dat")];
    CHECK(flagged.encrypted == 1 &&
          sandloader::read_binary(file, toc, *toc.find("x64/big.dat"), 0, &crypto()) == pattern(70000, 9));
    // A plain (tag 0) archive is rebuilt too: Enhanced AES-decrypts its names and NG-decrypts its entries.
    write_file(source, archive({{"setup2.xml", Kind::binary, text("<x/>")}}, 0, "dlc.rpf"));
    CHECK(sandloader::rebuild_reason(source, "dlc.rpf", crypto()) == "unencrypted tables");
    result = build(root, true, defaults(root));
    CHECK(result.rebuilt.size() == 1 &&
          verify(source, "dlc.rpf", 0, result.rebuilt.at(std::string(pack_archive))).files == 1);
    // Legacy keeps every archive untouched.
    write_file(source, input);
    result = build(root, false, defaults(root));
    CHECK(result.rebuilt.empty() && result.withheld.empty() && !logged("SL500") && !logged("REBUILT inspect"));
}

void encryption_decisions(const fs::path& root) {
    stock_game(root);
    const auto source = root / "SandLoader/mods" / fs::path(pack_archive);
    const std::vector<Item> files{{"setup2.xml", Kind::binary, text("<x/>")},
                                  {"data.meta", Kind::compressed, pattern(9000, 1), 1},
                                  {"run.ysc", Kind::resource, resource(10, "code")}};
    // A correctly keyed NG archive is served as it is.
    write_file(source, archive(files, sandloader::rpf_ng, "dlc.rpf"));
    CHECK(sandloader::rebuild_reason(source, "dlc.rpf", crypto()).empty());
    auto result = build(root, true, defaults(root));
    CHECK(result.rebuilt.empty() && result.withheld.empty() && logged("REBUILT inspect") && logged("reason=none"));
    // AES: Enhanced NG-decrypts every entry table, so it is rebuilt; its AES payloads (.ysc, flagged) become NG.
    write_file(source, archive(files, sandloader::rpf_aes, "dlc.rpf"));
    CHECK(sandloader::rebuild_reason(source, "dlc.rpf", crypto()) == "AES tables");
    result = build(root, true, defaults(root));
    CHECK(result.rebuilt.size() == 1 && result.withheld.empty() && logged("reason=AES tables"));
    CHECK(verify(source, "dlc.rpf", 0, result.rebuilt.at(std::string(pack_archive))).files == 3);
    // NG keyed for another name (a renamed archive) or another size: rebuilt; payload bytes stay as they are.
    for (auto [key_name, shift] :
         {std::pair{std::string("other.rpf"), std::uint64_t(0)}, {std::string("dlc.rpf"), std::uint64_t(512)}}) {
        write_file(source, archive(files, sandloader::rpf_ng, "dlc.rpf", key_name, shift));
        if (key_name == "other.rpf" && sandloader::rebuild_reason(source, "dlc.rpf", crypto()).empty())
            continue;  // same key slot by chance
        CHECK(sandloader::rebuild_reason(source, "dlc.rpf", crypto()) == "NG tables keyed for another name or size");
        result = build(root, true, defaults(root));
        CHECK(result.rebuilt.size() == 1 && logged("reason=NG tables keyed for another name or size"));
        CHECK(verify(source, key_name, shift, result.rebuilt.at(std::string(pack_archive))).files == 3);
    }
    // An NG root with an OPEN nested archive (the problem is named by its path) and an AES root with one.
    auto child = archive({{"c.bin", Kind::binary, text("child")}}, sandloader::rpf_open, "child.rpf");
    auto with_child = files;
    with_child.push_back({"x64/child.rpf", Kind::binary, child});
    write_file(source, archive(with_child, sandloader::rpf_ng, "dlc.rpf"));
    CHECK(sandloader::rebuild_reason(source, "dlc.rpf", crypto()) == "x64/child.rpf: OPEN tables");
    result = build(root, true, defaults(root));
    CHECK(result.rebuilt.size() == 1 && logged("reason=x64/child.rpf: OPEN tables"));
    CHECK(verify(source, "dlc.rpf", 0, result.rebuilt.at(std::string(pack_archive))).archives == 2);
    write_file(source, archive(with_child, sandloader::rpf_aes, "dlc.rpf"));
    result = build(root, true, defaults(root));
    CHECK(result.rebuilt.size() == 1 && logged("reason=AES tables"));
    CHECK(verify(source, "dlc.rpf", 0, result.rebuilt.at(std::string(pack_archive))).archives == 2);
    // Without NG material: an NG archive cannot be inspected and is served as before; an OPEN one cannot be rebuilt.
    auto aes_only = root / "aes-only";
    stock_game(aes_only);
    write_test_crypto(aes_only);
    for (auto name : {"ng-decrypt.bin", "ng-encrypt.bin"}) fs::remove(aes_only / "SandLoader.keys" / name);
    write_file(aes_only / "SandLoader/mods" / fs::path(pack_archive),
               archive(files, sandloader::rpf_ng, "dlc.rpf", "other.rpf"));
    write_file(aes_only / "SandLoader/mods/update/x64/dlcpacks/second/dlc.rpf",
               archive(files, sandloader::rpf_open, "dlc.rpf"));
    capture.clear();
    result = sandloader::build_patches(aes_only, sandloader::discover(aes_only / "SandLoader/mods"),
                                       aes_only / "module", true, tracer(), {}, nullptr);
    CHECK(result.rebuilt.empty() &&
          result.withheld == std::vector<std::string>({"update/x64/dlcpacks/second/dlc.rpf"}));
    CHECK(logged("WARN SL590 REBUILT archive=update/x64/dlcpacks/second/dlc.rpf"));
    // The declined switch (an in-game OPEN reader taking over) serves the archive as it is, neither rebuilt nor withheld.
    write_file(source, archive(files, sandloader::rpf_open, "dlc.rpf"));
    auto declined = defaults(root);
    std::vector<std::string> asked;
    declined.rebuild_wanted = [&](const sandloader::Override& whole, std::string_view reason) {
        asked.push_back(whole.archive_path + " " + std::string(reason));
        return false;
    };
    result = build(root, true, declined);
    CHECK(result.rebuilt.empty() && result.withheld.empty() &&
          asked == std::vector<std::string>({std::string(pack_archive) + " OPEN tables"}));
}

void reuse_and_determinism(const fs::path& root) {
    stock_game(root);
    const auto source = root / "SandLoader/mods" / fs::path(pack_archive);
    write_file(source, archive(open_pack(), sandloader::rpf_open, "dlc.rpf"));
    // Cache off: every build rebuilds, with identical bytes and the same key folder.
    auto off = defaults(root);
    off.enabled = false;
    auto first = build(root, true, off, root / "first"), second = build(root, true, off, root / "second");
    const auto a = first.rebuilt.at(std::string(pack_archive)), b = second.rebuilt.at(std::string(pack_archive));
    CHECK(a.lexically_relative(root / "first") == b.lexically_relative(root / "second") &&
          sandloader::read_loose(a) == sandloader::read_loose(b));
    CHECK(logged("reused=false"));
    // Cache on: built once, then reused untouched.
    auto on = defaults(root);
    auto built = build(root, true, on);
    const auto output = built.rebuilt.at(std::string(pack_archive));
    CHECK(logged("reused=false") && sandloader::read_loose(output) == sandloader::read_loose(a));
    auto written = fs::last_write_time(output);
    auto again = build(root, true, on);
    CHECK(logged("reused=true") && again.rebuilt.at(std::string(pack_archive)) == output &&
          fs::last_write_time(output) == written);
    // A live package generation names the startup's folder: it reuses the file even with the cache off, and never prunes.
    auto live = off;
    live.rebuilt_directory = root / "module/SandLoader/cache/rebuilt";
    auto generation = build(root, true, live, root / "session");
    CHECK(logged("reused=true") && generation.rebuilt.at(std::string(pack_archive)) == output &&
          fs::last_write_time(output) == written);
    // A damaged output is rebuilt in place.
    {
        std::fstream damage(output, std::ios::binary | std::ios::in | std::ios::out);
        damage.seekp(700);
        damage.put('X');
    }
    build(root, true, on);
    CHECK(logged("reused=false") && sandloader::read_loose(output) == sandloader::read_loose(a));
    // A changed input changes the key: a new folder replaces (and prunes) the old one.
    auto items = open_pack();
    items[0].bytes = text("<SSetupData>changed</SSetupData>");
    write_file(source, archive(items, sandloader::rpf_open, "dlc.rpf"));
    auto changed = build(root, true, on);
    const auto& next = changed.rebuilt.at(std::string(pack_archive));
    CHECK(logged("reused=false") && next != output && !fs::exists(output.parent_path()) && fs::exists(next));
    verify(source, "dlc.rpf", 0, next);
    // So does a different conversion identity (a bridge appears).
    if (!fake_bridge.empty()) {
        auto bridged = on;
        bridged.convert.library = fake_bridge;
        auto converted = build(root, true, bridged);
        CHECK(converted.rebuilt.at(std::string(pack_archive)) != next && !fs::exists(next.parent_path()));
    }
    // No longer needed (the mod is gone): pruned on the next startup build.
    const auto last = build(root, true, on).rebuilt.at(std::string(pack_archive));
    fs::remove(source);
    auto gone = build(root, true, on);
    CHECK(gone.rebuilt.empty() && !fs::exists(last.parent_path()));
}

void failures(const fs::path& root) {
    stock_game(root);
    const auto mods = root / "SandLoader/mods";
    // A Legacy model needs a conversion that is unavailable: that archive alone is withheld and left out of dlclist.xml.
    write_file(mods / fs::path(pack_archive), archive({{"setup2.xml", Kind::binary, text("<x/>")},
                                                       {"x64/car.ydr", Kind::resource, resource(165, "legacy")}},
                                                      sandloader::rpf_open, "dlc.rpf"));
    // A nested archive whose tables are damaged.
    auto broken = archive(
        {{"setup2.xml", Kind::binary, text("<x/>")},
         {"x64/bad.rpf", Kind::binary, archive({{"b.bin", Kind::binary, text("b")}}, sandloader::rpf_open, "bad.rpf")}},
        sandloader::rpf_open, "dlc.rpf");
    write_file(mods / "update/x64/dlcpacks/broken/dlc.rpf", broken);
    std::uint64_t bad = 0;
    {
        sandloader::ArchiveFile file(mods / "update/x64/dlcpacks/broken/dlc.rpf");
        auto toc = sandloader::read_toc(file, 0);
        bad = toc.entries[*toc.find("x64/bad.rpf")].offset();
    }
    for (std::size_t i = 16; i < 64; ++i) broken[static_cast<std::size_t>(bad) + i] = 0xEE;
    write_file(mods / "update/x64/dlcpacks/broken/dlc.rpf", broken);
    // A good one beside them still loads.
    write_file(mods / "update/x64/dlcpacks/good/dlc.rpf",
               archive({{"setup2.xml", Kind::binary, text("<g/>")}}, sandloader::rpf_open, "dlc.rpf"));
    auto result = build(root, true, defaults(root));
    CHECK(result.rebuilt.size() == 1 && result.rebuilt.contains("update/x64/dlcpacks/good/dlc.rpf"));
    CHECK(result.withheld.size() == 2 && result.rebuild_failures.size() == 2);
    CHECK(std::find(result.withheld.begin(), result.withheld.end(), std::string(pack_archive)) !=
          result.withheld.end());
    bool legacy = false, damaged = false;
    for (const auto& line : result.rebuild_failures) {
        legacy = legacy || (line.starts_with(std::string(pack_archive) + ": ") &&
                            line.find("x64/car.ydr: Legacy resource was not converted") != std::string::npos);
        damaged = damaged || (line.starts_with("update/x64/dlcpacks/broken/dlc.rpf: ") &&
                              line.find("x64/bad.rpf") != std::string::npos);
    }
    CHECK(legacy && damaged);
    CHECK(logged("WARN SL590 REBUILT archive=update/x64/dlcpacks/mypack/dlc.rpf mod=Loose files withheld:"));
    CHECK(dlclist(root, result) == "<Paths>\n\t\t<Item>dlcpacks:/good/</Item>\r\n</Paths>");
    CHECK(!logged("SL500 REBUILT archive=update/x64/dlcpacks/mypack"));
    // Nothing half-written is left behind.
    for (const auto& entry : fs::recursive_directory_iterator(root / "module/SandLoader/cache/rebuilt"))
        CHECK(!entry.path().string().ends_with(".tmp"));
}

// Large resources keep their size in the RSC7 header, over parts of the version; Legacy ones cannot be converted (the
// bridge's output must stay below the sentinel). keep_unconverted keeps such members instead of withholding the archive.
void large_and_unconverted(const fs::path& root) {
    stock_game(root);
    const auto source = root / "SandLoader/mods" / fs::path(pack_archive);
    const std::size_t big = (16u << 20) + 300;
    auto large = [&](std::uint32_t version) { return resource(version, std::string(big - 16, 't')); };
    write_file(source, archive({{"setup2.xml", Kind::binary, text("<x/>")}, {"x64/huge.ytd", Kind::resource, large(5)}},
                               sandloader::rpf_open, "dlc.rpf"));
    auto result = build(root, true, defaults(root));
    CHECK(result.withheld.empty() && result.rebuilt.size() == 1);
    {
        sandloader::ArchiveFile file(result.rebuilt.at(std::string(pack_archive)));
        auto toc = sandloader::read_toc(file, 0, &crypto(), "dlc.rpf", file.size());
        auto huge = toc.entries[*toc.find("x64/huge.ytd")];
        CHECK(huge.stored == 0xffffff && sandloader::stored_length(huge, file.read(huge.offset(), 16)) == big);
    }
    CHECK(verify(source, "dlc.rpf", 0, result.rebuilt.at(std::string(pack_archive))).files == 2);
    // A large Legacy texture and a Legacy model without a bridge: withheld, or kept with keep_unconverted.
    write_file(source, archive({{"setup2.xml", Kind::binary, text("<x/>")},
                                {"x64/huge.ytd", Kind::resource, large(13)},
                                {"x64/car.ydr", Kind::resource, resource(165, "legacy")}},
                               sandloader::rpf_open, "dlc.rpf"));
    result = build(root, true, defaults(root));
    CHECK(result.rebuilt.empty() && result.withheld.size() == 1);
    auto keep = defaults(root);
    keep.rebuild_keep_unconverted = true;
    result = build(root, true, keep);
    CHECK(result.withheld.empty() && result.rebuilt.size() == 1 && logged("converted=0 unconverted=2"));
    CHECK(verify(source, "dlc.rpf", 0, result.rebuilt.at(std::string(pack_archive))).files == 3);
    // The policy is part of the key: the strict build does not reuse the lenient archive.
    result = build(root, true, defaults(root));
    CHECK(result.rebuilt.empty() && result.withheld.size() == 1);
}

void conversion(const fs::path& root) {
    if (fake_bridge.empty()) return;
    stock_game(root);
    const auto source = root / "SandLoader/mods" / fs::path(pack_archive);
    auto inner = archive({{"tex.ytd", Kind::resource, resource(13, "legacy texture")},
                          {"keep.ybn", Kind::resource, resource(43, "Enhanced col")}},
                         sandloader::rpf_open, "maps.rpf");
    write_file(source, archive({{"setup2.xml", Kind::binary, text("<x/>")},
                                {"x64/car.ydr", Kind::resource, resource(165, "legacy model")},
                                {"x64/maps.rpf", Kind::binary, inner}},
                               sandloader::rpf_open, "dlc.rpf"));
    auto options = defaults(root);
    options.convert.library = fake_bridge;
    auto result = build(root, true, options);
    for (const auto& line : result.rebuild_failures) std::cerr << "rebuild failure: " << line << '\n';
    CHECK(result.withheld.empty() && result.rebuilt.size() == 1 && logged("converted=2"));
    CHECK(logged("SL106 CONVERT converted path=update/x64/dlcpacks/mypack/dlc.rpf/x64/car.ydr"));
    CHECK(logged("SL106 CONVERT converted path=update/x64/dlcpacks/mypack/dlc.rpf/x64/maps.rpf/tex.ytd"));
    // The fake bridge sets the target version, XORs the body with 0x20 and appends "+fake".
    auto fake = [](Bytes bytes, std::uint32_t version) {
        std::memcpy(bytes.data() + 4, &version, 4);
        for (std::size_t i = 16; i < bytes.size(); ++i) bytes[i] ^= 0x20;
        bytes.insert(bytes.end(), {'+', 'f', 'a', 'k', 'e'});
        return bytes;
    };
    std::map<std::string, Bytes> converted{{"x64/car.ydr", fake(resource(165, "legacy model"), 159)},
                                           {"x64/maps.rpf/tex.ytd", fake(resource(13, "legacy texture"), 5)}};
    auto counts = verify(source, "dlc.rpf", 0, result.rebuilt.at(std::string(pack_archive)), converted);
    CHECK(counts.archives == 2 && counts.files == 4);
    sandloader::ArchiveFile file(result.rebuilt.at(std::string(pack_archive)));
    auto toc = sandloader::read_toc(file, 0, &crypto(), "dlc.rpf", file.size());
    CHECK(toc.entries[*toc.find("x64/car.ydr")].stored == converted["x64/car.ydr"].size());
    // A warm build reuses the archive without converting again.
    build(root, true, options);
    CHECK(logged("reused=true") && !logged("SL106"));
    // ConvertLegacyAssets=0: the Legacy model cannot be used, so the archive is withheld.
    options.convert.enabled = false;
    result = build(root, true, options);
    CHECK(result.rebuilt.empty() && result.withheld.size() == 1);
}

// ~96 MiB OPEN archive written and checked in 1 MiB chunks: the rebuild streams it (peak memory stays far below its size).
void streaming(const fs::path& root) {
    stock_game(root);
    const auto source = root / "SandLoader/mods" / fs::path(pack_archive);
    constexpr std::size_t files = 24, file_bytes = 4u << 20, chunk = 1u << 20;
    sandloader::Toc toc;
    toc.names = {0};
    toc.encryption = sandloader::rpf_open;
    sandloader::Entry dir;
    dir.kind = EntryKind::directory;
    dir.first = 1;
    dir.count = files;
    toc.entries.push_back(dir);
    for (std::size_t i = 0; i < files; ++i) {
        auto name = std::format("f{:02}.bin", i);
        sandloader::Entry e;
        e.name = static_cast<std::uint32_t>(toc.names.size());
        e.size = file_bytes;
        toc.names.insert(toc.names.end(), name.begin(), name.end());
        toc.names.push_back(0);
        toc.entries.push_back(e);
    }
    toc.names.resize((toc.names.size() + 15) & ~std::size_t(15));
    auto offset = sandloader::align_sector(16 + toc.entries.size() * 16 + toc.names.size());
    for (std::size_t i = 1; i < toc.entries.size(); ++i) {
        toc.entries[i].blocks = static_cast<std::uint32_t>(offset / 512);
        offset += file_bytes;
    }
    auto block = [&](std::size_t file, std::size_t part) {
        return pattern(chunk, static_cast<unsigned>(file * 16 + part));
    };
    {
        fs::create_directories(source.parent_path());
        std::ofstream out(source, std::ios::binary);
        auto header = sandloader::encode_toc(toc);
        header.resize(static_cast<std::size_t>(sandloader::align_sector(header.size())));
        out.write(reinterpret_cast<const char*>(header.data()), static_cast<std::streamsize>(header.size()));
        for (std::size_t f = 0; f < files; ++f)
            for (std::size_t p = 0; p < file_bytes / chunk; ++p) {
                auto bytes = block(f, p);
                out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            }
        CHECK(out.good());
    }
    // A tiny build first: each build loads the crypto material (the explicit NG encryption table alone is ~53 MiB), a
    // fixed cost that is not the archive's.
    auto warm = root / "warm";
    stock_game(warm);
    write_file(warm / "SandLoader/mods" / fs::path(pack_archive),
               archive({{"setup2.xml", Kind::binary, text("<x/>")}}, sandloader::rpf_open, "dlc.rpf"));
    CHECK(build(warm, true, defaults(warm)).rebuilt.size() == 1);
    PROCESS_MEMORY_COUNTERS before{}, after{};
    CHECK(GetProcessMemoryInfo(GetCurrentProcess(), &before, sizeof before));
    auto started = std::chrono::steady_clock::now();
    auto result = build(root, true, defaults(root));
    auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    CHECK(GetProcessMemoryInfo(GetCurrentProcess(), &after, sizeof after));
    CHECK(result.rebuilt.size() == 1);
    const auto output = result.rebuilt.at(std::string(pack_archive));
    const auto grown =
        after.PeakWorkingSetSize > before.PeakWorkingSetSize ? after.PeakWorkingSetSize - before.PeakWorkingSetSize : 0;
    std::cout << std::format("streaming: {} MiB archive rebuilt in {} ms, peak working set grew {} MiB\n",
                             fs::file_size(source) >> 20, elapsed, grown >> 20);
    CHECK(grown < (32u << 20));
    sandloader::ArchiveFile file(output);
    auto rebuilt = sandloader::read_toc(file, 0, &crypto(), "dlc.rpf", file.size());
    CHECK(rebuilt.encryption == sandloader::rpf_ng && rebuilt.entries.size() == files + 1);
    for (std::size_t f = 0; f < files; ++f) {
        const auto& e = rebuilt.entries[f + 1];
        CHECK(e.size == file_bytes && rebuilt.name(f + 1) == std::format("f{:02}.bin", f));
        for (std::size_t p = 0; p < file_bytes / chunk; ++p)
            CHECK(file.read(e.offset() + p * chunk, chunk) == block(f, p));
    }
}
}  // namespace
int main(int argc, char** argv) {
    try {
        if (argc >= 2) fake_bridge = fs::absolute(argv[1]);
        auto base = fs::temp_directory_path() / ("sandloader-rebuild-" + std::to_string(std::random_device{}()));
        streaming(base / "streaming");
        open_archives(base / "open");
        encryption_decisions(base / "decisions");
        reuse_and_determinism(base / "reuse");
        failures(base / "failures");
        large_and_unconverted(base / "large");
        conversion(base / "conversion");
        std::error_code ignored;
        fs::remove_all(base, ignored);
        std::cout << "Rebuilt archives: OPEN/plain/AES/mis-keyed NG detection, NG tables per name and size, .ysc and "
                     "flagged payloads, "
                     "correct NG left alone, reuse, determinism, pruning, failure isolation, Legacy untouched and "
                     "conversion passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
