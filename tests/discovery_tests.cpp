#include "core/crypto_discovery.hpp"
#include "fixtures.hpp"
#include "import_probe.hpp"
#include <windows.h>
#include <bcrypt.h>
#include <iostream>
#include <random>
#include "sandloader/cache.hpp"
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
decltype(&BCryptOpenAlgorithmProvider) open_algorithm = nullptr;
unsigned sha_provider_calls = 0;
NTSTATUS WINAPI reject_sha_provider(BCRYPT_ALG_HANDLE* handle, LPCWSTR algorithm, LPCWSTR implementation, ULONG flags) {
    if (std::wstring_view(algorithm) == BCRYPT_SHA1_ALGORITHM) {
        ++sha_provider_calls;
        return static_cast<NTSTATUS>(0xc00000bb);
    }
    return open_algorithm(handle, algorithm, implementation, flags);
}

void installed_builder(const sandloader::fs::path& game, const sandloader::fs::path& output,
                       const sandloader::Crypto& crypto) {
    sandloader::ArchiveFile archive(game / "update/update.rpf");
    auto toc = sandloader::read_toc(archive, 0, &crypto);
    auto index = toc.find("common/data/dlclist.xml");
    CHECK(index);
    auto original = sandloader::read_binary(archive, toc, *index, 0, &crypto);
    auto replacement = original;
    const std::string marker = "\r\n<!-- SandLoader read-only builder fixture -->\r\n";
    replacement.insert(replacement.end(), marker.begin(), marker.end());
    sandloader::Discovery mods;
    auto mod = sandloader::classify({}, "update/update.rpf/common/data/dlclist.xml");
    mod.generated = replacement;
    sandloader::add_override(mods, std::move(mod));
    sandloader::fs::create_directories(output);
    auto result = sandloader::build_patches(game, mods, output);
    for (const auto& error : result.diagnostics) std::cerr << error << '\n';
    CHECK(result.diagnostics.empty() && result.patches.size() == 1);
    const auto& patch = result.patches[0];
    CHECK(patch.path == "update/update.rpf");
    auto prefix = archive.read(0, 16 + toc.entries.size() * 16 + toc.names.size());
    auto original_prefix = prefix;
    CHECK(sandloader::overlay_read(patch, 0, prefix, prefix.size()) == prefix.size());
    write_file(output / "patched-toc.bin", prefix);
    sandloader::ArchiveFile metadata(output / "patched-toc.bin");
    auto patched =
        sandloader::read_toc(metadata, 0, &crypto, "update.rpf", std::max(archive.size(), patch.virtual_size));
    CHECK(patched.find("common/data/dlclist.xml") == index);
    const auto& entry = patched.entries[*index];
    sandloader::Bytes payload(static_cast<std::size_t>(entry.length()));
    auto physical =
        entry.offset() < archive.size() ? std::min<std::uint64_t>(payload.size(), archive.size() - entry.offset()) : 0;
    if (physical) {
        auto bytes = archive.read(entry.offset(), static_cast<std::size_t>(physical));
        std::copy(bytes.begin(), bytes.end(), payload.begin());
    }
    CHECK(sandloader::overlay_read(patch, entry.offset(), payload, static_cast<std::size_t>(physical)) ==
          payload.size());
    if (entry.encrypted == 1) crypto.transform(payload, sandloader::rpf_ng, patched.name(*index), entry.size, false);
    if (entry.stored) payload = sandloader::inflate_raw(payload, entry.size);
    CHECK(payload == replacement);
    if (sandloader::detect_enhanced(game)) {
        CHECK(result.patched_cache == output / "SandLoader/cache/rpf.cache");
        auto original_cache = sandloader::read_loose(game / "rpf.cache");
        auto restamped = original_cache;
        sandloader::restamp_cache(restamped);
        CHECK(restamped == original_cache);
        auto header = sandloader::find_cached_toc(original_cache, std::span(original_prefix).subspan(16, 64));
        CHECK(header);
        auto cache = sandloader::read_loose(result.patched_cache);
        auto offset = 16 + *index * 16;
        CHECK(*header + offset <= cache.size() && cache.size() - *header - offset >= 16);
        CHECK(std::equal(prefix.begin() + offset, prefix.begin() + offset + 16, cache.begin() + *header + offset));
        CHECK(sandloader::read_loose(game / "rpf.cache") == original_cache);
    } else
        CHECK(result.patched_cache.empty());
    CHECK(archive.read(0, original_prefix.size()) == original_prefix);
    CHECK(sandloader::read_binary(archive, toc, *index, 0, &crypto) == original);
    std::cout << "read-only installed XML patch builder, decoded payload and cached entry verification passed\n";
}

// Optional inspection of the installed Enhanced workload; all outputs stay under build.
void installed_mods(const sandloader::fs::path& game, const sandloader::fs::path& output,
                    const sandloader::Crypto& crypto) {
    CHECK(sandloader::detect_enhanced(game));
    auto discovery = sandloader::discover(game / "SandLoader/mods");
    CHECK(discovery.diagnostics.empty());
    // This check currently covers top-level binary overrides and whole-archive routing.
    for (const auto& mod : discovery.overrides)
        if (!mod.inner_path.empty()) CHECK(sandloader::archive_segments(mod.archive_path).size() == 1);
    sandloader::fs::create_directories(output);
    std::ofstream log(output / "verification.log", std::ios::trunc);
    CHECK(log.good());
    auto stock_cache = sandloader::read_loose(game / "rpf.cache");
    auto result = sandloader::build_patches(game, discovery, output, true,
                                            sandloader::Trace([&](std::string_view line) { log << line << '\n'; }));
    CHECK(result.diagnostics.empty() && !result.patched_cache.empty());
    auto cache = sandloader::read_loose(result.patched_cache), restamped = cache;
    sandloader::restamp_cache(restamped);
    CHECK(restamped == cache);
    sandloader::ArchiveFile cached(result.patched_cache);
    auto overrides = discovery.overrides;
    for (auto name : {"dlclist.xml", "gameconfig.xml"}) {
        auto path = output / "SandLoader" / "cache" / name;
        bool suppressed =
            std::string_view(name) == "dlclist.xml" ? discovery.suppress_dlclist : discovery.suppress_gameconfig;
        if (!discovery.dlc_packs.empty() && !suppressed) {
            CHECK(sandloader::fs::exists(path));
            overrides.push_back(sandloader::classify(path, std::string("update/update.rpf/common/data/") + name));
        }
    }
    unsigned verified = 0, redirects = 0, unchanged = 0;
    for (const auto& patch : result.patches) {
        sandloader::ArchiveFile archive(game / patch.path);
        auto stock = sandloader::read_toc(archive, 0, &crypto);
        auto signature = archive.read(16, 64);
        auto header = sandloader::find_cached_toc(stock_cache, signature);
        CHECK(header);
        auto toc = sandloader::read_toc(cached, *header, &crypto, archive.name(), archive.size());
        auto prefix = archive.read(0, 16 + stock.entries.size() * 16 + stock.names.size());
        for (const auto& mod : overrides) {
            if (mod.archive_path != patch.path || mod.inner_path.empty()) continue;
            auto index = toc.find(mod.inner_path);
            CHECK(index);
            const auto& entry = toc.entries[*index];
            CHECK(entry.kind == sandloader::EntryKind::binary);
            sandloader::Bytes payload(static_cast<std::size_t>(entry.length()));
            auto physical = entry.offset() < archive.size()
                                ? std::min<std::uint64_t>(payload.size(), archive.size() - entry.offset())
                                : 0;
            if (physical) {
                auto bytes = archive.read(entry.offset(), static_cast<std::size_t>(physical));
                std::copy(bytes.begin(), bytes.end(), payload.begin());
            }
            CHECK(sandloader::overlay_read(patch, entry.offset(), payload, static_cast<std::size_t>(physical)) ==
                  payload.size());
            if (entry.encrypted == 1)
                crypto.transform(payload, sandloader::rpf_ng, toc.name(*index), entry.size, false);
            if (entry.stored) payload = sandloader::inflate_raw(payload, entry.size);
            CHECK(payload == sandloader::read_loose(mod.disk_path));
            log << "VERIFIED payload " << mod.relative_path << " bytes=" << payload.size() << '\n';
            ++verified;
        }
        // Added rows can shift indices/name offsets; untouched file metadata must survive.
        auto walk = [&](auto&& self, std::size_t directory, const std::string& parent) -> void {
            const auto& dir = stock.entries[directory];
            for (std::size_t i = dir.first; i < dir.first + dir.count; ++i) {
                auto path = parent + stock.name(i);
                if (stock.entries[i].kind == sandloader::EntryKind::directory) {
                    self(self, i, path + "/");
                    continue;
                }
                if (std::any_of(overrides.begin(), overrides.end(), [&](const auto& mod) {
                        return mod.archive_path == patch.path && mod.inner_path == path;
                    }))
                    continue;
                auto index = toc.find(path);
                CHECK(index);
                auto entry = toc.entries[*index];
                entry.name = stock.entries[i].name;
                CHECK(entry == stock.entries[i]);
                ++unchanged;
            }
        };
        walk(walk, 0, "");
        CHECK(archive.read(0, prefix.size()) == prefix);
    }
    for (const auto& [suffix, target] : discovery.redirects) {
        auto route = sandloader::redirect_for(discovery, (game / suffix).generic_string());
        CHECK(route && *route == target);
        sandloader::ArchiveFile archive(*route);
        CHECK(archive.size() >= 16);
        (void)sandloader::read_toc(archive, 0, &crypto);
        ++redirects;
    }
    CHECK(verified ==
          std::count_if(overrides.begin(), overrides.end(), [](const auto& mod) { return !mod.inner_path.empty(); }));
    CHECK(sandloader::read_loose(game / "rpf.cache") == stock_cache);
    log << "VERIFIED overrides=" << verified << " redirects=" << redirects << " unchanged_entries=" << unchanged
        << '\n';
    log.close();
    CHECK(log.good());
    std::cout << "installed workload: " << verified << " decoded overrides, " << redirects << " archive routes, "
              << unchanged << " unchanged entry records passed\n";
}

int main(int argc, char** argv) {
    try {
        auto root = sandloader::fs::current_path() / "discovery-fixtures";
        sandloader::Bytes key(32);
        for (unsigned i = 0; i < 32; ++i) key[i] = static_cast<std::uint8_t>(i);
        std::array<std::uint8_t, 20> fingerprint{};
        CHECK(BCryptHash(BCRYPT_SHA1_ALG_HANDLE, nullptr, 0, key.data(), 32, fingerprint.data(), 20) == 0);
        sandloader::Bytes exe(1024 * 1024 + 64, 0x77);
        std::copy(key.begin(), key.end(), exe.begin() + 1024 * 1024 - 16);
        write_file(root / "synthetic.exe", exe);
        CHECK(sandloader::crypto_detail::scan_aes_key(root / "synthetic.exe", fingerprint) == key);
        CHECK(sandloader::crypto_detail::scan_aes_key(root / "synthetic.exe").empty());
        write_file(root / "tiny.exe", sandloader::Bytes(31));
        CHECK(sandloader::crypto_detail::scan_aes_key(root / "tiny.exe", fingerprint).empty());
        sandloader::Bytes unaligned(48);
        std::copy(key.begin(), key.end(), unaligned.begin() + 1);
        write_file(root / "unaligned.exe", unaligned);
        CHECK(sandloader::crypto_detail::scan_aes_key(root / "unaligned.exe", fingerprint).empty());
        write_file(root / "GTA5.exe", sandloader::Bytes(64, 0));
        write_file(root / "GTA5_Enhanced.exe", key);
        CHECK(sandloader::crypto_detail::find_game_key(root, fingerprint) == key);
        {
            ImportProbe probe(GetModuleHandleW(nullptr), "BCryptOpenAlgorithmProvider");
            open_algorithm = reinterpret_cast<decltype(open_algorithm)>(probe.original);
            probe.replace(reinterpret_cast<void*>(&reject_sha_provider));
            CHECK(sandloader::crypto_detail::scan_aes_key(root / "GTA5_Enhanced.exe", fingerprint) == key);
            CHECK(!sandloader::crypto_detail::is_game_key(key));
            CHECK(sha_provider_calls == 0);
        }
        {
            struct Lock {
                HANDLE file;
                ~Lock() {
                    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
                }
            } first{CreateFileW((root / "GTA5.exe").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr)};
            CHECK(first.file != INVALID_HANDLE_VALUE);
            CHECK(sandloader::crypto_detail::find_game_key(root, fingerprint) == key);
            Lock second{
                CreateFileW((root / "GTA5_Enhanced.exe").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr)};
            CHECK(second.file != INVALID_HANDLE_VALUE);
            CHECK(sandloader::crypto_detail::find_game_key(root, fingerprint).empty());
        }
        CHECK(sandloader::crypto_detail::find_game_key(root, fingerprint) == key);
        CHECK(!sandloader::crypto_detail::is_game_key(key));
        std::mt19937 random(0x39700);
        for (unsigned sample = 0; sample < 64; ++sample) {
            sandloader::Bytes candidate(32);
            for (auto& byte : candidate) byte = static_cast<std::uint8_t>(random());
            std::array<std::uint8_t, 20> expected{};
            CHECK(BCryptHash(BCRYPT_SHA1_ALG_HANDLE, nullptr, 0, candidate.data(), 32, expected.data(), 20) == 0);
            write_file(root / "fingerprint.exe", candidate);
            CHECK(sandloader::crypto_detail::scan_aes_key(root / "fingerprint.exe", expected) == candidate);
            candidate[sample % 32] ^= 0x80;
            write_file(root / "fingerprint.exe", candidate);
            CHECK(sandloader::crypto_detail::scan_aes_key(root / "fingerprint.exe", expected).empty());
        }
        auto missing = root / "no-material";
        write_file(missing / "outer.rpf", fixture({{"file.bin", sandloader::Bytes(8, 'O')}}));
        sandloader::Discovery mods;
        auto mod = sandloader::classify({}, "outer.rpf/file.bin");
        mod.generated = sandloader::Bytes(16, 'N');
        sandloader::add_override(mods, std::move(mod));
        auto unavailable = sandloader::build_patches(missing, mods);
        CHECK(unavailable.patches.empty() && unavailable.diagnostics.size() == 1);
        CHECK(unavailable.diagnostics[0].find("crypto material unavailable") != std::string::npos);
        sandloader::Bytes mask(154069);
        sandloader::crypto_detail::material_mask(mask, key, true);
        write_file(root / "synthetic-mask.bin", mask);
        // The embedded material is an optional build input; when present, a non-game key must not decode it.
        if (const auto embedded = sandloader::crypto_detail::embedded_ng_material(); !embedded.empty()) {
            CHECK(embedded.size() == 154069);
            bool rejected = false;
            try {
                sandloader::crypto_detail::decode_ng_material(embedded, key);
            } catch (const std::runtime_error&) { rejected = true; }
            CHECK(rejected);
        }
        write_file(root / "SandLoader.keys/aes.bin", key);
        auto aes_only = sandloader::Crypto::load(root / "SandLoader.keys");
        auto aes_bytes = key;
        aes_only.transform(aes_bytes, sandloader::rpf_aes, {}, 0, true);
        aes_only.transform(aes_bytes, sandloader::rpf_aes, {}, 0, false);
        CHECK(aes_bytes == key);
        // The decoder must retain its key/table prefix and tolerate valid trailing data.
        sandloader::Bytes decoded(sandloader::Crypto::decrypt_bytes + 256 + 128, 0x5a);
        auto packed = sandloader::deflate_raw(decoded);
        sandloader::Crypto(key).transform(packed, sandloader::rpf_aes, {}, 0, true);
        sandloader::crypto_detail::material_mask(packed, key, true);
        auto unpacked = sandloader::crypto_detail::decode_ng_material(packed, key);
        CHECK(unpacked.size() == sandloader::Crypto::decrypt_bytes + 256);
        CHECK(std::equal(unpacked.begin(), unpacked.end(), decoded.begin()));
        // Supplied decrypt-only material must be sufficient to derive encryption.
        auto reference_root = sandloader::fs::current_path() / "crypto-fixtures";
        CHECK(sandloader::fs::exists(reference_root / "SandLoader.keys/ng-decrypt.bin"));
        {
            sandloader::Crypto derived({}, sandloader::read_loose(reference_root / "SandLoader.keys/ng-decrypt.bin"));
            auto plain = sandloader::read_loose(reference_root / "ng-plain.bin"), transformed = plain;
            derived.transform(transformed, sandloader::rpf_ng, "test.rpf", 41, true);
            CHECK(transformed == sandloader::read_loose(reference_root / "ng-cipher.bin"));
            write_file(root / "derived-cipher.bin", transformed);
            derived.transform(transformed, sandloader::rpf_ng, "test.rpf", 41, false);
            CHECK(transformed == plain);
            bool rejected_table = false;
            try {
                sandloader::Crypto invalid({}, sandloader::Bytes(sandloader::Crypto::decrypt_bytes));
            } catch (const std::runtime_error&) { rejected_table = true; }
            CHECK(rejected_table);
        }
        CHECK(argc <= 3 && (argc != 3 || std::string_view(argv[2]) == "--mods"));
        if (argc >= 2) {
            auto game = sandloader::fs::path(argv[1]);
            for (auto name : {"aes.bin", "ng-decrypt.bin", "ng-encrypt.bin"})
                CHECK(!sandloader::fs::exists(game / "SandLoader.keys" / name));
            auto automatic = sandloader::Crypto::load(game / "SandLoader.keys");
            if (argc == 3) installed_mods(game, root / "installed-mods", automatic);
            installed_builder(
                game, root / (sandloader::fs::exists(game / "GTA5.exe") ? "legacy-builder" : "enhanced-builder"),
                automatic);
            sandloader::Bytes plain(64);
            for (unsigned i = 0; i < 64; ++i) plain[i] = static_cast<std::uint8_t>(i * 17);
            auto cipher = plain;
            automatic.transform(cipher, sandloader::rpf_ng, "test.rpf", 65536, true);
            CHECK(cipher != plain);
            auto label = sandloader::fs::exists(game / "GTA5.exe") ? "legacy" : "enhanced";
            write_file(root / (std::string("installed-ng-") + label + ".bin"), cipher);
            automatic.transform(cipher, sandloader::rpf_ng, "test.rpf", 65536, false);
            CHECK(cipher == plain);
            for (unsigned length = 0; length < 101; ++length) {
                cipher = plain;
                automatic.transform(cipher, sandloader::rpf_ng, "test.rpf", length, true);
                automatic.transform(cipher, sandloader::rpf_ng, "test.rpf", length, false);
                CHECK(cipher == plain);
            }
            sandloader::ArchiveFile archive(game / "update/update.rpf");
            auto toc = sandloader::read_toc(archive, 0, &automatic);
            CHECK(sandloader::encode_toc(toc, &automatic) ==
                  archive.read(0, 16 + toc.entries.size() * 16 + toc.names.size()));
            std::cout << "read-only installed archive TOC round trip and automatically derived NG cipher passed\n";
        }
        std::cout << "automatic discovery tests passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
