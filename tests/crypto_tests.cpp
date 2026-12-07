#include "sandloader/crypto.hpp"
#include <iostream>
#include <stdexcept>
#include "fixtures.hpp"
#include <cstring>
#include <random>
#include "import_probe.hpp"
#include <bcrypt.h>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
decltype(&BCryptEncrypt) observed_encrypt = nullptr;
unsigned encrypt_calls = 0;
unsigned fail_encrypt_on = 1;
bool partial_encrypt_output = false;
unsigned provider_calls = 0, property_calls = 0;
decltype(&BCryptOpenAlgorithmProvider) observed_provider = nullptr;
decltype(&BCryptGenerateSymmetricKey) observed_key = nullptr;
decltype(&BCryptEncrypt) observed_transform = nullptr;
decltype(&BCryptSetProperty) observed_property = nullptr;
decltype(&BCryptDecrypt) observed_decrypt = nullptr;
unsigned decrypt_calls = 0, fail_decrypt_on = 1;
bool corrupt_decrypted_directory = false;
NTSTATUS WINAPI report_decrypt_failure(BCRYPT_KEY_HANDLE key, PUCHAR input, ULONG length, VOID* padding, PUCHAR iv,
                                       ULONG iv_length, PUCHAR output, ULONG capacity, ULONG* written, ULONG flags) {
    auto status = observed_decrypt(key, input, length, padding, iv, iv_length, output, capacity, written, flags);
    if (++decrypt_calls == fail_decrypt_on && status >= 0) {
        if (corrupt_decrypted_directory && capacity >= 16) std::fill_n(output + 8, 4, 0xff);
        return static_cast<NTSTATUS>(0xc0000001);
    }
    return status;
}
void toc_decryption_failure(const sandloader::fs::path& root, const sandloader::Bytes& key) {
    sandloader::Crypto crypto(key);
    auto disk = fixture({{"file.bin", sandloader::Bytes(8, 'O')}});
    write_file(root / "plain.rpf", disk);
    {
        sandloader::ArchiveFile file(root / "plain.rpf");
        auto toc = sandloader::read_toc(file, 0);
        toc.encryption = sandloader::rpf_aes;
        auto prefix = sandloader::encode_toc(toc, &crypto);
        std::copy(prefix.begin(), prefix.end(), disk.begin());
    }
    write_file(root / "aes.rpf", disk);
    ImportProbe probe(GetModuleHandleW(nullptr), "BCryptDecrypt");
    observed_decrypt = reinterpret_cast<decltype(observed_decrypt)>(probe.original);
    probe.replace(reinterpret_cast<void*>(&report_decrypt_failure));
    for (unsigned failed_call : {1u, 2u}) {
        decrypt_calls = 0;
        fail_decrypt_on = failed_call;
        sandloader::ArchiveFile file(root / "aes.rpf");
        auto toc = sandloader::read_toc(file, 0, &crypto);
        CHECK(decrypt_calls == 2 && toc.find("file.bin") == 1);
        CHECK(sandloader::read_binary(file, toc, 1) == sandloader::Bytes(8, 'O'));
    }
    decrypt_calls = 0;
    fail_decrypt_on = 1;
    corrupt_decrypted_directory = true;
    bool rejected = false;
    try {
        sandloader::ArchiveFile file(root / "aes.rpf");
        sandloader::read_toc(file, 0, &crypto);
    } catch (const std::runtime_error& error) {
        rejected = std::string_view(error.what()).find("directory range") != std::string_view::npos;
    }
    corrupt_decrypted_directory = false;
    CHECK(rejected && decrypt_calls == 2 && sandloader::read_loose(root / "aes.rpf") == disk);
}
NTSTATUS WINAPI fail_provider(BCRYPT_ALG_HANDLE*, LPCWSTR, LPCWSTR, ULONG) {
    ++provider_calls;
    return static_cast<NTSTATUS>(0xc0000001);
}
NTSTATUS WINAPI positive_provider(BCRYPT_ALG_HANDLE* handle, LPCWSTR algorithm, LPCWSTR implementation, ULONG flags) {
    auto status = observed_provider(handle, algorithm, implementation, flags);
    return status == 0 ? 1 : status;
}
NTSTATUS WINAPI positive_key(BCRYPT_ALG_HANDLE algorithm, BCRYPT_KEY_HANDLE* handle, PUCHAR object, ULONG object_size,
                             PUCHAR secret, ULONG secret_size, ULONG flags) {
    auto status = observed_key(algorithm, handle, object, object_size, secret, secret_size, flags);
    return status == 0 ? 1 : status;
}
NTSTATUS WINAPI positive_transform(BCRYPT_KEY_HANDLE key, PUCHAR input, ULONG length, VOID* padding, PUCHAR iv,
                                   ULONG iv_length, PUCHAR output, ULONG capacity, ULONG* written, ULONG flags) {
    auto status = observed_transform(key, input, length, padding, iv, iv_length, output, capacity, written, flags);
    return status == 0 ? 1 : status;
}
void cached_nested_additions(const sandloader::fs::path& root, const sandloader::Bytes& key,
                             const sandloader::Bytes& material) {
    sandloader::Crypto crypto(key, material);
    for (auto mode : {sandloader::rpf_open, sandloader::rpf_aes, sandloader::rpf_ng}) {
        auto directory = root / std::to_string(mode);
        write_file(directory / "SandLoader.keys/aes.bin", key);
        write_file(directory / "SandLoader.keys/ng-decrypt.bin", material);
        auto leaf = fixture({{"old.bin", {'O'}}});
        write_file(directory / "leaf.rpf", leaf);
        sandloader::Toc toc;
        {
            sandloader::ArchiveFile file(directory / "leaf.rpf");
            toc = sandloader::read_toc(file, 0);
        }
        toc.encryption = mode;
        auto prefix = sandloader::encode_toc(toc, &crypto);
        std::copy(prefix.begin(), prefix.end(), leaf.begin());
        write_file(directory / "leaf.rpf", leaf);
        auto child = fixture({{"leaf.rpf", leaf}});
        auto disk = fixture({{"child.rpf", child}});
        write_file(directory / "outer.rpf", disk);
        constexpr std::uint64_t base = 1024;
        sandloader::Bytes cache(1024);
        cache[0] = 'H';
        cache[1] = 'S';
        cache[2] = 'H';
        cache[3] = 'R';
        cache[16] = 1;
        std::copy_n(leaf.begin(), 80, cache.begin() + 64);
        write_file(directory / "rpf.cache", cache);
        sandloader::Discovery mods;
        for (auto [name, size] : {std::pair{"empty000000.bin", 0u}, {"large000000.bin", 1536u}}) {
            auto mod = sandloader::classify({}, std::string("outer.rpf/child.rpf/leaf.rpf/") + name);
            mod.generated = sandloader::Bytes(size, 'N');
            sandloader::add_override(mods, std::move(mod));
        }
        auto result = sandloader::build_patches(directory, mods);
        CHECK(result.diagnostics.empty() && result.patches.size() == 1 && !result.patched_cache.empty());
        const auto& patch = result.patches[0];
        CHECK(patch.virtual_size == 0 && patch.original_size == 0 && patch.spans.size() == 2);
        CHECK(patch.spans[0].offset == disk.size() && patch.spans[0].bytes.empty());
        CHECK(patch.spans[1].offset == disk.size() && patch.spans[1].bytes == sandloader::Bytes(1536, 'N'));
        auto output = materialize(disk, patch);
        write_file(directory / "patched.rpf", output);
        CHECK(std::equal(disk.begin(), disk.end(), output.begin()));
        sandloader::ArchiveFile cached(result.patched_cache), archive(directory / "patched.rpf");
        auto expanded = sandloader::read_toc(cached, 64, &crypto, "leaf.rpf", leaf.size());
        CHECK(expanded.encryption == mode && expanded.entries.size() == 4 && expanded.names.size() == 48);
        for (auto [name, size] : {std::pair{"empty000000.bin", 0u}, {"large000000.bin", 1536u}}) {
            auto index = expanded.find(name);
            CHECK(index);
            const auto& entry = expanded.entries[*index];
            CHECK(entry.stored == 0 && entry.encrypted == 0 && entry.size == size);
            CHECK(base + entry.offset() == disk.size());
            CHECK(sandloader::read_binary(archive, expanded, *index, base, &crypto) == sandloader::Bytes(size, 'N'));
        }
        auto old = expanded.find("old.bin");
        CHECK(old);
        CHECK(sandloader::read_binary(archive, expanded, *old, base, &crypto) == sandloader::Bytes{'O'});
        CHECK(sandloader::read_loose(directory / "outer.rpf") == disk &&
              sandloader::read_loose(directory / "rpf.cache") == cache);
    }
}
void aes_statuses(const sandloader::Bytes& key, const sandloader::Bytes& plain, const sandloader::Bytes& cipher) {
    sandloader::Crypto crypto(key);
    for (bool provider : {true, false}) {
        ImportProbe probe(GetModuleHandleW(nullptr),
                          provider ? "BCryptOpenAlgorithmProvider" : "BCryptGenerateSymmetricKey");
        if (provider) {
            observed_provider = reinterpret_cast<decltype(observed_provider)>(probe.original);
            probe.replace(reinterpret_cast<void*>(&positive_provider));
        } else {
            observed_key = reinterpret_cast<decltype(observed_key)>(probe.original);
            probe.replace(reinterpret_cast<void*>(&positive_key));
        }
        for (bool encrypt : {false, true}) {
            sandloader::Bytes bytes(17, 0x55);
            bool failed = false;
            try {
                crypto.transform(bytes, sandloader::rpf_aes, {}, 0, encrypt);
            } catch (const sandloader::AesError&) { failed = true; }
            CHECK(failed && bytes == sandloader::Bytes(17, 0x55));
        }
    }
    for (bool encrypt : {false, true}) {
        ImportProbe probe(GetModuleHandleW(nullptr), encrypt ? "BCryptEncrypt" : "BCryptDecrypt");
        observed_transform = reinterpret_cast<decltype(observed_transform)>(probe.original);
        probe.replace(reinterpret_cast<void*>(&positive_transform));
        auto bytes = encrypt ? plain : cipher;
        crypto.transform(bytes, sandloader::rpf_aes, {}, 0, encrypt);
        CHECK(bytes == (encrypt ? cipher : plain));
    }
}
NTSTATUS WINAPI report_property_failure(BCRYPT_HANDLE object, LPCWSTR property, PUCHAR bytes, ULONG count,
                                        ULONG flags) {
    ++property_calls;
    auto status = observed_property(object, property, bytes, count, flags);
    return status < 0 ? status : static_cast<NTSTATUS>(0xc0000001);
}
void aes_short_buffers(const sandloader::Bytes& key) {
    sandloader::Crypto available(key), missing;
    ImportProbe probe(GetModuleHandleW(nullptr), "BCryptOpenAlgorithmProvider");
    provider_calls = 0;
    probe.replace(reinterpret_cast<void*>(&fail_provider));
    for (auto crypto : {&available, &missing})
        for (bool encrypt : {false, true})
            for (unsigned size : {0u, 1u, 15u}) {
                sandloader::Bytes bytes(size, 0x55);
                crypto->transform(bytes, sandloader::rpf_aes, {}, 0, encrypt);
                CHECK(bytes == sandloader::Bytes(size, 0x55));
            }
    CHECK(provider_calls == 0);
    sandloader::Bytes block(16, 0x55);
    bool failed = false;
    try {
        available.transform(block, sandloader::rpf_aes, {}, 0, true);
    } catch (const sandloader::AesError&) { failed = true; }
    CHECK(failed && provider_calls == 1 && block == sandloader::Bytes(16, 0x55));
}
NTSTATUS WINAPI fail_first_encrypt(BCRYPT_KEY_HANDLE key, PUCHAR input, ULONG length, VOID* padding, PUCHAR iv,
                                   ULONG iv_length, PUCHAR output, ULONG capacity, ULONG* written, ULONG flags) {
    if (++encrypt_calls == fail_encrypt_on) {
        if (partial_encrypt_output) std::fill_n(output, std::min<ULONG>(capacity, 4), 0xe3);
        return static_cast<NTSTATUS>(0xc0000001);
    }
    return observed_encrypt(key, input, length, padding, iv, iv_length, output, capacity, written, flags);
}
void full_toc_encryption_failure(const sandloader::fs::path& root, const sandloader::Bytes& key) {
    sandloader::Crypto crypto(key);
    for (unsigned mode = 0; mode < 3; ++mode) {
        auto directory = root / std::to_string(mode);
        write_file(directory / "SandLoader.keys/aes.bin", key);
        auto child = fixture({{"file.bin", sandloader::Bytes(8, 'O')}});
        write_file(directory / "child.rpf", child);
        {
            sandloader::ArchiveFile file(directory / "child.rpf");
            auto toc = sandloader::read_toc(file, 0);
            toc.encryption = sandloader::rpf_aes;
            auto prefix = sandloader::encode_toc(toc, &crypto);
            std::copy(prefix.begin(), prefix.end(), child.begin());
        }
        auto disk = mode == 2 ? fixture({{"child.rpf", child}}) : child;
        write_file(directory / "outer.rpf", disk);
        sandloader::Bytes cache(1024);
        cache[0] = 'H';
        cache[1] = 'S';
        cache[2] = 'H';
        cache[3] = 'R';
        cache[16] = 1;
        if (mode == 1) {
            write_file(directory / "GTA5_Enhanced.exe", {});
            std::copy_n(disk.begin(), 80, cache.begin() + 64);
            write_file(directory / "rpf.cache", cache);
        }
        sandloader::Discovery mods;
        auto mod = sandloader::classify({}, mode == 2 ? "outer.rpf/child.rpf/file.bin" : "outer.rpf/new.bin");
        sandloader::Bytes replacement(600);
        std::mt19937 random(15);
        for (auto& b : replacement) b = static_cast<std::uint8_t>(random());
        mod.generated = replacement;
        sandloader::add_override(mods, std::move(mod));
        auto baseline = sandloader::build_patches(directory, mods);
        CHECK(baseline.diagnostics.empty());
        auto get_toc = [&](const sandloader::BuildResult& result) {
            if (mode == 1) {
                auto bytes = sandloader::read_loose(result.patched_cache);
                return sandloader::Bytes(bytes.begin() + 64, bytes.begin() + 64 + 88);
            }
            for (const auto& span : result.patches[0].spans)
                if (span.offset == (mode == 2 ? disk.size() : 0)) return span.bytes;
            throw std::runtime_error("expected full TOC span missing");
        };
        auto baseline_toc = get_toc(baseline);
        const std::size_t entries_size = mode == 2 ? 32 : 48;
        const std::size_t names_size = mode == 2 ? 16 : 24;
        for (unsigned failed_call : {1u, 2u}) {
            auto expected = baseline_toc;
            auto begin = failed_call == 1 ? 16 : 16 + entries_size;
            auto count = failed_call == 1 ? entries_size : names_size;
            crypto.transform(std::span(expected).subspan(begin, count), sandloader::rpf_aes, {}, 0, false);
            std::fill_n(expected.begin() + begin, 4, 0xe3);
            sandloader::BuildResult result;
            {
                ImportProbe probe(GetModuleHandleW(nullptr), "BCryptEncrypt");
                observed_encrypt = reinterpret_cast<decltype(observed_encrypt)>(probe.original);
                encrypt_calls = 0;
                fail_encrypt_on = failed_call;
                partial_encrypt_output = true;
                probe.replace(reinterpret_cast<void*>(&fail_first_encrypt));
                result = sandloader::build_patches(directory, mods);
            }
            fail_encrypt_on = 1;
            partial_encrypt_output = false;
            CHECK(result.diagnostics.empty() && result.patches.size() == 1 && encrypt_calls == 2);
            CHECK(get_toc(result) == expected);
            CHECK(result.patches[0].virtual_size == baseline.patches[0].virtual_size);
            CHECK(sandloader::read_loose(directory / "outer.rpf") == disk);
            if (mode == 1) CHECK(sandloader::read_loose(directory / "rpf.cache") == cache);
        }
    }
}
void toc_encryption_failure(const sandloader::fs::path& root, const sandloader::Bytes& key, bool enhanced) {
    sandloader::Crypto crypto(key);
    write_file(root / "SandLoader.keys/aes.bin", key);
    auto child = fixture({{"a.bin", sandloader::Bytes(256, 'O')}, {"b.bin", sandloader::Bytes(256, 'O')}});
    write_file(root / "child.rpf", child);
    {
        sandloader::ArchiveFile file(root / "child.rpf");
        auto toc = sandloader::read_toc(file, 0);
        toc.encryption = sandloader::rpf_aes;
        auto prefix = sandloader::encode_toc(toc, &crypto);
        std::copy(prefix.begin(), prefix.end(), child.begin());
    }
    auto disk = fixture({{"child.rpf", child}, {"fit.bin", sandloader::Bytes(256, 'O')}});
    write_file(root / "outer.rpf", disk);
    sandloader::Bytes cache(2048);
    cache[0] = 'H';
    cache[1] = 'S';
    cache[2] = 'H';
    cache[3] = 'R';
    cache[16] = 2;
    if (enhanced) {
        write_file(root / "GTA5_Enhanced.exe", {});
        std::copy_n(disk.begin(), 80, cache.begin() + 64);
        std::copy_n(child.begin(), 80, cache.begin() + 512);
        write_file(root / "rpf.cache", cache);
    }
    sandloader::Discovery mods;
    for (auto path : {"child.rpf/a.bin", "child.rpf/b.bin", "fit.bin"}) {
        auto mod = sandloader::classify({}, std::string("outer.rpf/") + path);
        mod.generated = sandloader::Bytes(128, 'N');
        sandloader::add_override(mods, std::move(mod));
    }
    sandloader::BuildResult result;
    {
        ImportProbe probe(GetModuleHandleW(nullptr), "BCryptEncrypt");
        observed_encrypt = reinterpret_cast<decltype(observed_encrypt)>(probe.original);
        encrypt_calls = 0;
        probe.replace(reinterpret_cast<void*>(&fail_first_encrypt));
        result = sandloader::build_patches(root, mods);
    }
    CHECK(result.patches.size() == 1 && result.diagnostics.size() == 1);
    CHECK(encrypt_calls == 2 && result.diagnostics[0].find("AES transform failed") != std::string::npos);
    const auto& patch = result.patches[0];
    CHECK(patch.spans.size() == 5);
    auto output = materialize(disk, patch);
    write_file(root / "patched.rpf", output);
    sandloader::ArchiveFile file(root / "patched.rpf");
    auto outer = sandloader::read_toc(file, 0);
    CHECK(sandloader::read_binary(file, outer, 2) == sandloader::Bytes(128, 'N'));
    auto toc = sandloader::read_toc(file, 512, &crypto, "child.rpf", child.size());
    unsigned edited = 0;
    for (unsigned i = 1; i <= 2; ++i) {
        if (toc.entries[i].size == 128) {
            ++edited;
            CHECK(sandloader::read_binary(file, toc, i, 512) == sandloader::Bytes(128, 'N'));
        } else {
            CHECK(toc.entries[i].size == 256);
            auto start = 512 + 16 + i * 16;
            CHECK(std::equal(disk.begin() + start, disk.begin() + start + 16, output.begin() + start));
        }
    }
    CHECK(edited == 1 && sandloader::read_loose(root / "outer.rpf") == disk);
    if (enhanced) {
        auto committed = sandloader::read_loose(result.patched_cache);
        CHECK(std::equal(output.begin() + 544, output.begin() + 576, committed.begin() + 544));
        CHECK(std::equal(output.begin() + 48, output.begin() + 64, committed.begin() + 112));
        CHECK(sandloader::read_loose(root / "rpf.cache") == cache);
    }
}
void compressed_traversal_order(const sandloader::fs::path& root, const sandloader::Bytes& key,
                                const sandloader::Bytes& material) {
    sandloader::Crypto crypto(key, material);
    write_file(root / "SandLoader.keys/aes.bin", key);
    write_file(root / "SandLoader.keys/ng-decrypt.bin", material);
    auto child = fixture({{"file.bin", sandloader::Bytes(8, 'O')}});
    write_file(root / "child.rpf", child);
    {
        sandloader::ArchiveFile file(root / "child.rpf");
        auto toc = sandloader::read_toc(file, 0);
        toc.encryption = sandloader::rpf_ng;
        toc.source_name = "child.rpf";
        toc.source_length = 64;
        auto bytes = sandloader::encode_toc(toc, &crypto);
        std::copy(bytes.begin(), bytes.end(), child.begin());
    }
    for (bool invalid_header : {false, true}) {
        if (invalid_header) child[0] = 0;
        auto disk = fixture({{"child.rpf", child}, {"good.bin", sandloader::Bytes(8, 'O')}});
        write_file(root / "outer.rpf", disk);
        {
            sandloader::ArchiveFile file(root / "outer.rpf");
            auto toc = sandloader::read_toc(file, 0);
            toc.entries[1].stored = 64;
            auto bytes = sandloader::encode_toc(toc);
            std::copy(bytes.begin(), bytes.end(), disk.begin());
        }
        write_file(root / "outer.rpf", disk);
        sandloader::Discovery mods;
        for (auto path : {"outer.rpf/child.rpf/file.bin", "outer.rpf/good.bin"}) {
            auto mod = sandloader::classify({}, path);
            mod.generated = sandloader::Bytes(64, 'N');
            sandloader::add_override(mods, std::move(mod));
        }
        auto result = sandloader::build_patches(root, mods);
        CHECK(result.patches.size() == 1 && result.diagnostics.size() == 1);
        CHECK(result.diagnostics[0].find(invalid_header ? "invalid RPF7" : "nested archive is compressed") !=
              std::string::npos);
        write_file(root / "patched.rpf", materialize(disk, result.patches[0]));
        sandloader::ArchiveFile file(root / "patched.rpf");
        auto toc = sandloader::read_toc(file, 0);
        CHECK(toc.entries[1].stored == 64 && file.read(512, child.size()) == child);
        CHECK(sandloader::read_binary(file, toc, 2) == sandloader::Bytes(64, 'N'));
        CHECK(sandloader::read_loose(root / "outer.rpf") == disk);
    }
}
void aliased_ng_traversal(const sandloader::fs::path& root, const sandloader::Bytes& key, sandloader::Bytes material) {
    std::fill_n(material.begin(), sandloader::Crypto::key_bytes, 0);
    for (unsigned index = 0; index < 101; ++index) material[index * 272 + 256] = static_cast<std::uint8_t>(index);
    sandloader::Crypto crypto(key, material);
    write_file(root / "SandLoader.keys/aes.bin", key);
    write_file(root / "SandLoader.keys/ng-decrypt.bin", material);
    auto child = fixture({{"file.bin", sandloader::Bytes(256, 'O')}});
    write_file(root / "child.rpf", child);
    sandloader::Toc first;
    {
        sandloader::ArchiveFile file(root / "child.rpf");
        first = sandloader::read_toc(file, 0);
    }
    first.encryption = sandloader::rpf_ng;
    first.source_name = "first.rpf";
    first.names.assign(256, 'n');
    first.names.back() = 0;
    first.entries[1].name = 1;
    auto encoded = sandloader::encode_toc(first, &crypto);
    std::copy(encoded.begin(), encoded.end(), child.begin());
    write_file(root / "child.rpf", child);
    sandloader::Toc second;
    std::string second_name;
    bool found = false;
    std::uint32_t second_length = static_cast<std::uint32_t>(child.size());
    {
        sandloader::ArchiveFile file(root / "child.rpf");
        for (unsigned attempt = 0; attempt < 101; ++attempt, ++second_length) {
            second = sandloader::read_toc(file, 0, &crypto, "second.rpf", second_length);
            second_name = sandloader::lower_ascii(second.name(1));
            if (!second_name.empty() && second_name != first.name(1) &&
                std::all_of(second_name.begin(), second_name.end(), [](char c) { return c >= 'a' && c <= 'z'; })) {
                found = true;
                break;
            }
        }
    }
    CHECK(found && second.find(second_name) == 1);
    auto disk = fixture({{"first.rpf", child}, {"second.rpf", {}}});
    write_file(root / "outer.rpf", disk);
    {
        sandloader::ArchiveFile file(root / "outer.rpf");
        auto parent = sandloader::read_toc(file, 0);
        parent.entries[2].blocks = parent.entries[1].blocks;
        parent.entries[2].size = second_length;
        encoded = sandloader::encode_toc(parent);
        std::copy(encoded.begin(), encoded.end(), disk.begin());
    }
    write_file(root / "outer.rpf", disk);
    sandloader::Discovery mods;
    auto one = sandloader::classify({}, "outer.rpf/first.rpf/" + first.name(1));
    one.generated = sandloader::Bytes(128, 'A');
    sandloader::add_override(mods, std::move(one));
    auto two = sandloader::classify({}, "outer.rpf/second.rpf/" + second_name);
    two.generated = sandloader::Bytes(64, 'B');
    sandloader::add_override(mods, std::move(two));
    auto result = sandloader::build_patches(root, mods);
    for (const auto& message : result.diagnostics) std::cerr << message << '\n';
    CHECK(result.diagnostics.empty() && result.patches.size() == 1 && result.patches[0].virtual_size == 0);
    write_file(root / "patched.rpf", materialize(disk, result.patches[0]));
    sandloader::ArchiveFile file(root / "patched.rpf");
    auto patched = sandloader::read_toc(file, 512, &crypto, "first.rpf", child.size());
    CHECK(patched.entries[1].name == second.entries[1].name);
    CHECK(sandloader::read_binary(file, patched, 1, 512, &crypto) == sandloader::Bytes(64, 'B'));
    CHECK(sandloader::read_loose(root / "outer.rpf") == disk);
}
int main() {
    try {
        sandloader::Bytes key{0x60, 0x3d, 0xeb, 0x10, 0x15, 0xca, 0x71, 0xbe, 0x2b, 0x73, 0xae,
                              0xf0, 0x85, 0x7d, 0x77, 0x81, 0x1f, 0x35, 0x2c, 0x07, 0x3b, 0x61,
                              0x08, 0xd7, 0x2d, 0x98, 0x10, 0xa3, 0x09, 0x14, 0xdf, 0xf4};
        sandloader::Bytes plain{0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96, 0xe9,
                                0x3d, 0x7e, 0x11, 0x73, 0x93, 0x17, 0x2a, 0x55};
        sandloader::Bytes expected{0xf3, 0xee, 0xd1, 0xbd, 0xb5, 0xd2, 0xa0, 0x3c, 0x06,
                                   0x4b, 0x5a, 0x7e, 0x3d, 0xb1, 0x81, 0xf8, 0x55};
        sandloader::Crypto crypto(key);
        auto data = plain;
        aes_short_buffers(key);
        aes_statuses(key, plain, expected);
        toc_decryption_failure(sandloader::fs::current_path() / "crypto-fixtures/decrypt-failure", key);
        {
            ImportProbe probe(GetModuleHandleW(nullptr), "BCryptSetProperty");
            observed_property = reinterpret_cast<decltype(observed_property)>(probe.original);
            property_calls = 0;
            probe.replace(reinterpret_cast<void*>(&report_property_failure));
            crypto.transform(data, sandloader::rpf_aes, {}, 0, true);
            CHECK(data == expected);
            crypto.transform(data, sandloader::rpf_aes, {}, 0, false);
            CHECK(data == plain && property_calls == 2);
        }
        full_toc_encryption_failure(sandloader::fs::current_path() / "crypto-fixtures/full-aes-failure", key);
        for (bool enhanced : {false, true})
            toc_encryption_failure(sandloader::fs::current_path() / "crypto-fixtures" /
                                       (enhanced ? "aes-failure-enhanced" : "aes-failure"),
                                   key, enhanced);
        crypto.transform(data, sandloader::rpf_aes, "test.rpf", 100, true);
        CHECK(data == expected);
        crypto.transform(data, sandloader::rpf_aes, "test.rpf", 100, false);
        CHECK(data == plain);
        bool rejected = false;
        try {
            sandloader::Crypto{}.transform(data, sandloader::rpf_ng, "test.rpf", 100, true);
        } catch (const std::runtime_error&) { rejected = true; }
        CHECK(rejected);
        // Synthetic invertible tables exercise all 17 rounds without game key material.
        sandloader::Bytes decrypt(sandloader::Crypto::decrypt_bytes), encrypt(sandloader::Crypto::encrypt_bytes);
        auto put = [](std::uint8_t* p, std::uint32_t value) { std::memcpy(p, &value, 4); };
        for (std::size_t i = 0; i < sandloader::Crypto::key_bytes; i += 4)
            put(decrypt.data() + i, static_cast<std::uint32_t>(i * 7919 + 17));
        const unsigned order[]{0, 7, 10, 13, 1, 4, 11, 14, 2, 5, 8, 15, 3, 6, 9, 12};
        for (unsigned r = 0; r < 17; ++r)
            for (unsigned index = 0; index < 16; ++index) {
                unsigned position = index;
                if (r >= 2 && r <= 15)
                    position =
                        static_cast<unsigned>(std::find(std::begin(order), std::end(order), index) - std::begin(order));
                unsigned byte_position = position % 4;
                for (unsigned b = 0; b < 256; ++b) {
                    put(decrypt.data() + sandloader::Crypto::key_bytes + ((r * 16 + index) * 256 + b) * 4,
                        b << (byte_position * 8));
                    put(encrypt.data() + ((r * 16 + index) * 256 + b) * 4, b << ((index % 4) * 8));
                }
                auto lut = encrypt.data() + sandloader::Crypto::table_bytes + (r * 16 + index) * 196608;
                for (unsigned n = 0; n < 65536; ++n) {
                    lut[n] = static_cast<std::uint8_t>(byte_position == 0 ? n & 255 : n >> 8);
                    lut[65536 + n] = static_cast<std::uint8_t>(byte_position == 0   ? 0
                                                               : byte_position == 1 ? n & 255
                                                                                    : n >> 8);
                    lut[131072 + n] = static_cast<std::uint8_t>(byte_position < 2    ? 0
                                                                : byte_position == 2 ? n & 255
                                                                                     : n >> 8);
                }
            }
        sandloader::Crypto ng(key, decrypt, encrypt);
        cached_nested_additions(sandloader::fs::current_path() / "crypto-fixtures/cached-additions", key, decrypt);
        compressed_traversal_order(sandloader::fs::current_path() / "crypto-fixtures/compressed-traversal", key,
                                   decrypt);
        aliased_ng_traversal(sandloader::fs::current_path() / "crypto-fixtures/aliased-ng", key, decrypt);
        data = plain;
        ng.transform(data, sandloader::rpf_ng, "TEST.RPF", 0x100000029, true);
        auto cipher = data;
        CHECK(cipher != plain && cipher.back() == plain.back());
        ng.transform(data, sandloader::rpf_ng, "test.rpf", 41, false);
        CHECK(data == plain);
        auto root = sandloader::fs::current_path() / "crypto-fixtures";
        write_file(root / "SandLoader.keys/aes.bin", key);
        write_file(root / "SandLoader.keys/ng-decrypt.bin", decrypt);
        write_file(root / "SandLoader.keys/ng-encrypt.bin", encrypt);
        write_file(root / "ng-plain.bin", plain);
        write_file(root / "ng-cipher.bin", cipher);
        auto original_data = sandloader::Bytes(200, 'A');
        auto compressed = sandloader::deflate_raw(original_data);
        auto disk = fixture({{"file.bin", compressed}});
        write_file(root / "encrypted.rpf", disk);
        sandloader::Toc toc;
        {
            sandloader::ArchiveFile file(root / "encrypted.rpf");
            toc = sandloader::read_toc(file, 0);
        }
        toc.encryption = sandloader::rpf_ng;
        toc.entries[1].size = 200;
        toc.entries[1].stored = static_cast<std::uint32_t>(compressed.size());
        toc.entries[1].encrypted = 1;
        ng.transform(compressed, sandloader::rpf_ng, "file.bin", 200, true);
        std::copy(compressed.begin(), compressed.end(), disk.begin() + 512);
        auto encoded = sandloader::encode_toc(toc, &ng);
        std::copy(encoded.begin(), encoded.end(), disk.begin());
        write_file(root / "encrypted.rpf", disk);
        sandloader::Bytes grown(1536);
        std::mt19937 random(7281);
        for (auto& b : grown) b = static_cast<std::uint8_t>(random());
        write_file(root / "grown.bin", grown);
        sandloader::Discovery mods;
        sandloader::add_override(mods, sandloader::classify(root / "grown.bin", "encrypted.rpf/file.bin"));
        auto result = sandloader::build_patches(root, mods);
        CHECK(result.diagnostics.empty() && result.patches.size() == 1);
        CHECK(result.patches[0].spans.back().offset == 16);
        CHECK(result.patches[0].spans.back().bytes.size() == toc.entries.size() * 16 + toc.names.size());
        auto rebuilt = materialize(disk, result.patches[0]);
        CHECK(rebuilt.size() > disk.size());
        write_file(root / "rebuilt.rpf", rebuilt);
        sandloader::ArchiveFile file(root / "rebuilt.rpf");
        auto new_toc = sandloader::read_toc(file, 0, &ng, "encrypted.rpf", rebuilt.size());
        CHECK(sandloader::read_binary(file, new_toc, 1, 0, &ng) == grown);
        auto odd_disk = disk;
        odd_disk.resize(512 + toc.entries[1].stored);
        auto odd_toc = toc;
        odd_toc.source_name = "unaligned.rpf";
        odd_toc.source_length = odd_disk.size();
        auto odd_prefix = sandloader::encode_toc(odd_toc, &ng);
        std::copy(odd_prefix.begin(), odd_prefix.end(), odd_disk.begin());
        write_file(root / "unaligned.rpf", odd_disk);
        sandloader::Discovery odd_mods;
        auto odd_mod = sandloader::classify({}, "unaligned.rpf/file.bin");
        sandloader::Bytes fitting_input(201, 'B');
        CHECK(sandloader::deflate_raw(fitting_input).size() <= toc.entries[1].stored);
        odd_mod.generated = fitting_input;
        sandloader::add_override(odd_mods, std::move(odd_mod));
        auto odd_result = sandloader::build_patches(root, odd_mods);
        CHECK(odd_result.diagnostics.empty());
        CHECK(odd_result.patches[0].virtual_size == 0 && odd_result.patches[0].original_size == 0);
        auto odd_bytes = materialize(odd_disk, odd_result.patches[0]);
        CHECK(odd_bytes.size() == odd_disk.size());
        write_file(root / "unaligned-result.rpf", odd_bytes);
        sandloader::ArchiveFile odd_file(root / "unaligned-result.rpf");
        auto odd_read = sandloader::read_toc(odd_file, 0, &ng, "unaligned.rpf");
        CHECK(sandloader::read_binary(odd_file, odd_read, 1, 0, &ng) == fitting_input);
        toc.source_name = "child.rpf";
        encoded = sandloader::encode_toc(toc, &ng);
        std::copy(encoded.begin(), encoded.end(), disk.begin());
        auto outer = fixture({{"child.rpf", disk}});
        write_file(root / "nested.rpf", outer);
        mods.overrides[0] = sandloader::classify(root / "grown.bin", "nested.rpf/child.rpf/file.bin");
        result = sandloader::build_patches(root, mods);
        CHECK(result.diagnostics.empty());
        auto nested = materialize(outer, result.patches[0]);
        write_file(root / "nested-result.rpf", nested);
        sandloader::ArchiveFile nested_file(root / "nested-result.rpf");
        auto outer_toc = sandloader::read_toc(nested_file, 0, &ng);
        const auto& child_entry = outer_toc.entries[1];
        CHECK(child_entry.offset() >= outer.size());
        auto child_toc = sandloader::read_toc(nested_file, child_entry.offset(), &ng, "child.rpf", child_entry.size);
        CHECK(sandloader::read_binary(nested_file, child_toc, 1, child_entry.offset(), &ng) == grown);
        auto zero_toc = toc;
        zero_toc.source_length = 0;
        auto zero_child = disk;
        encoded = sandloader::encode_toc(zero_toc, &ng);
        std::copy(encoded.begin(), encoded.end(), zero_child.begin());
        auto zero_outer = fixture({{"child.rpf", zero_child}});
        std::fill_n(zero_outer.begin() + 40, 4, 0);  // The parent declares length zero; the child bytes still exist.
        write_file(root / "zero-length.rpf", zero_outer);
        mods.overrides[0] = sandloader::classify({}, "zero-length.rpf/child.rpf/file.bin");
        mods.overrides[0].generated = fitting_input;
        result = sandloader::build_patches(root, mods);
        CHECK(result.diagnostics.empty() && result.patches.size() == 1);
        CHECK(result.patches[0].virtual_size == 0);
        auto zero_result = materialize(zero_outer, result.patches[0]);
        write_file(root / "zero-length-result.rpf", zero_result);
        sandloader::ArchiveFile zero_file(root / "zero-length-result.rpf");
        auto zero_read = sandloader::read_toc(zero_file, 512, &ng, "child.rpf", 0);
        CHECK(zero_read.source_length == 0);
        CHECK(sandloader::read_binary(zero_file, zero_read, 1, 512, &ng) == fitting_input);
        CHECK(sandloader::read_toc(zero_file, 0).entries[1].size == 0);
        toc.encryption = sandloader::rpf_aes;
        toc.entries[1].encrypted = 0;
        compressed = sandloader::deflate_raw(original_data);
        std::copy(compressed.begin(), compressed.end(), disk.begin() + 512);
        encoded = sandloader::encode_toc(toc, &ng);
        std::copy(encoded.begin(), encoded.end(), disk.begin());
        write_file(root / "aes.rpf", disk);
        mods.overrides[0] = sandloader::classify(root / "grown.bin", "aes.rpf/file.bin");
        result = sandloader::build_patches(root, mods);
        CHECK(result.diagnostics.empty());
        write_file(root / "aes-result.rpf", materialize(disk, result.patches[0]));
        CHECK(result.patches[0].spans.back().offset == 32 && result.patches[0].spans.back().bytes.size() == 16);
        sandloader::ArchiveFile aes_file(root / "aes-result.rpf");
        auto aes_toc = sandloader::read_toc(aes_file, 0, &ng);
        CHECK(sandloader::read_binary(aes_file, aes_toc, 1, 0, &ng) == grown);
        std::cout << "AES-256 vector, preserved tail, and unavailable-material rejection passed\n";
        std::cout << "NG 17-round inverse, key-length wrap, encrypted payload and grown-archive rekey passed\n";
        std::cout << "encrypted nested contiguous rebuild and AES TOC builder path passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
