#include "fixtures.hpp"
#include <iostream>

#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)

template <class F>
void rejects(F action) {
    bool rejected = false;
    try {
        action();
    } catch (const std::runtime_error&) { rejected = true; }
    CHECK(rejected);
}

void partial_reads(const sandloader::fs::path& root) {
    const sandloader::Bytes disk{'a', 'b', 'c', 'd', 'e', 'f'};
    write_file(root / "bytes.bin", disk);
    const sandloader::ArchivePatch patch{"bytes.bin", {{2, {'X', 'Y', 'Z'}, true}, {4, {'!', '?'}}}, 6, 10};
    auto file = sandloader::ArchiveFile(root / "bytes.bin", &patch);
    CHECK(file.read(1, 4) == sandloader::Bytes({'b', 'X', 'Y', '!'}));
    CHECK(file.read(4, 4) == sandloader::Bytes({'!', '?', 0, 0}));
    CHECK(file.read(8, 2) == sandloader::Bytes({0, 0}));
    CHECK(file.size() == 10 && file.read(10, 0).empty());
    CHECK(file.read(0, 2) == sandloader::Bytes({'a', 'b'}));
    rejects([&] { file.read(10, 1); });
    rejects([&] { file.read(11, 0); });
    rejects([&] { file.read(UINT64_MAX, 2); });
    rejects([&] { file.read(1, SIZE_MAX); });
    CHECK(sandloader::read_loose(root / "bytes.bin") == disk);
    sandloader::ArchiveFile unchanged(root / "bytes.bin");
    CHECK(unchanged.size() == 6 && unchanged.read(0, 6) == disk);
    rejects([&] { unchanged.read(5, 2); });
    const sandloader::ArchivePatch appended{"bytes.bin", {{8, {'Q', 'R'}, true}}};
    auto extended = sandloader::ArchiveFile(root / "bytes.bin", &appended);
    CHECK(extended.size() == 10 && extended.read(5, 5) == sandloader::Bytes({'f', 0, 0, 'Q', 'R'}));
    sandloader::Bytes hooked(2);
    CHECK(sandloader::overlay_read(patch, 2, hooked, 2) == 2 && hooked == sandloader::Bytes({0, 0}));
}

void nested_package(const sandloader::fs::path& root) {
    write_test_crypto(root);
    const auto disk = fixture({{"child.rpf", fixture({{"file.bin", {'S'}}})}, {"keep.bin", {'K'}}});
    write_file(root / "outer.rpf", disk);
    sandloader::Discovery discovery;
    discovery.packages.push_back({});
    auto mod = sandloader::classify({}, "outer.rpf/child.rpf/file.bin");
    mod.generated = sandloader::Bytes(1700, 'V');
    sandloader::add_override(discovery, std::move(mod));
    const auto built = sandloader::build_patches(root, discovery, {}, false);
    CHECK(built.diagnostics.empty() && built.patches.size() == 1);
    auto file = sandloader::ArchiveFile(root / "outer.rpf", &built.patches[0]);
    const auto outer = sandloader::read_toc(file, 0);
    CHECK(outer.source_length == file.size() && file.size() > disk.size());
    const auto& child = outer.entries.at(*outer.find("child.rpf"));
    CHECK(child.offset() >= disk.size());
    const auto nested = sandloader::read_toc(file, child.offset(), nullptr, "child.rpf", child.length());
    CHECK(sandloader::read_binary(file, nested, *nested.find("file.bin"), child.offset()) ==
          sandloader::Bytes(1700, 'V'));
    CHECK(sandloader::read_binary(file, outer, *outer.find("keep.bin")) == sandloader::Bytes({'K'}));
    CHECK(sandloader::read_loose(root / "outer.rpf") == disk);
}

void malformed_views(const sandloader::fs::path& root) {
    const sandloader::ArchivePatch overflow{"bytes.bin", {{UINT64_MAX, {'x', 'y'}}}};
    rejects([&] { auto file = sandloader::ArchiveFile(root / "bytes.bin", &overflow); });
    const sandloader::ArchivePatch wrong_source{"bytes.bin", {}, 7, 10};
    rejects([&] { auto file = sandloader::ArchiveFile(root / "bytes.bin", &wrong_source); });
    const sandloader::ArchivePatch far_span{"bytes.bin", {{UINT64_MAX - 1, {'x'}}}};
    auto sparse = sandloader::ArchiveFile(root / "bytes.bin", &far_span);
    CHECK(sparse.size() == UINT64_MAX && sparse.read(UINT64_MAX - 1, 1) == sandloader::Bytes({'x'}));
    rejects([&] { sparse.read(UINT64_MAX - 1, 2); });
}

int main() {
    try {
        const auto root = sandloader::fs::current_path() / "rpf-view-fixtures";
        partial_reads(root);
        nested_package(root);
        malformed_views(root);
        std::cout << "Immutable RPF views, partial overlays, nested package reads and malformed ranges passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
