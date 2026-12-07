#include "sandloader/rpf.hpp"
#include "fixtures.hpp"
#include <iostream>
#include <stdexcept>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
int main() {
    try {
        std::string text = "the quick brown fox jumps over the lazy dog. the quick brown fox jumps over the lazy dog.";
        sandloader::Bytes input(text.begin(), text.end());
        // Zopfli 1.0.3, 15 iterations, dynamic/final blocks; generated directly from upstream.
        const sandloader::Bytes expected{0x2b, 0xc9, 0x48, 0x55, 0x28, 0x2c, 0xcd, 0x4c, 0xce, 0x56, 0x48, 0x2a,
                                         0xca, 0x2f, 0xcf, 0x53, 0x48, 0xcb, 0xaf, 0x50, 0xc8, 0x2a, 0xcd, 0x2d,
                                         0x28, 0x56, 0xc8, 0x2f, 0x4b, 0x2d, 0x52, 0x00, 0x49, 0xe7, 0x24, 0x56,
                                         0x55, 0x2a, 0xa4, 0xe4, 0xa7, 0xeb, 0x29, 0x90, 0xa2, 0x18, 0x00};
        CHECK(sandloader::deflate_raw(input) == expected);
        CHECK(sandloader::inflate_raw(expected, input.size()) == input);
        CHECK(sandloader::deflate_raw({}) == sandloader::Bytes({3, 0}));
        sandloader::Bytes large(1000001, 'Q');
        CHECK(sandloader::inflate_raw(sandloader::deflate_raw(large), large.size()) == large);
        auto root = sandloader::fs::current_path() / "compression-fixtures";
        write_test_crypto(root);
        auto child = fixture({{"file.bin", sandloader::Bytes(expected.size(), 0)}});
        write_file(root / "child.rpf", child);
        {
            sandloader::ArchiveFile file(root / "child.rpf");
            auto toc = sandloader::read_toc(file, 0);
            toc.entries[1].stored = static_cast<std::uint32_t>(expected.size());
            toc.entries[1].size = static_cast<std::uint32_t>(input.size());
            auto prefix = sandloader::encode_toc(toc);
            std::copy(prefix.begin(), prefix.end(), child.begin());
        }
        auto original = fixture({{"child.rpf", child}});
        write_file(root / "outer.rpf", original);
        sandloader::Discovery mods;
        auto mod = sandloader::classify({}, "outer.rpf/child.rpf/file.bin");
        mod.generated = input;
        sandloader::add_override(mods, std::move(mod));
        auto result = sandloader::build_patches(root, mods);
        CHECK(result.diagnostics.empty());
        write_file(root / "fitting.rpf", materialize(original, result.patches.at(0)));
        sandloader::ArchiveFile file(root / "fitting.rpf");
        auto outer = sandloader::read_toc(file, 0);
        CHECK(outer.entries[1].offset() == 512);
        auto nested = sandloader::read_toc(file, 512);
        CHECK(sandloader::read_binary(file, nested, 1, 512) == input);
        std::cout << "Zopfli golden bytes, empty input, master-block boundary and nested slot fit passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
