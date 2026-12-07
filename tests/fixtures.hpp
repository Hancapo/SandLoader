#pragma once
#include "sandloader/rpf.hpp"
#include <algorithm>
#include <map>
#include <stdexcept>
inline void write_file(const sandloader::fs::path& path, const sandloader::Bytes& bytes) {
    sandloader::fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (!out) throw std::runtime_error("fixture write failed");
}
inline void write_test_crypto(const sandloader::fs::path& root) {
    write_file(root / "SandLoader.keys/aes.bin",
               sandloader::Bytes(32, 0x53));  // Synthetic override; cannot decrypt game data.
}
inline sandloader::Bytes fixture(std::vector<std::pair<std::string, sandloader::Bytes>> files) {
    sandloader::Toc toc;
    toc.names = {0};
    sandloader::Entry root;
    root.kind = sandloader::EntryKind::directory;
    root.first = 1;
    root.count = static_cast<std::uint32_t>(files.size());
    toc.entries.push_back(root);
    for (auto& [name, bytes] : files) {
        sandloader::Entry e;
        e.name = static_cast<std::uint32_t>(toc.names.size());
        e.size = static_cast<std::uint32_t>(bytes.size());
        toc.names.insert(toc.names.end(), name.begin(), name.end());
        toc.names.push_back(0);
        toc.entries.push_back(e);
    }
    toc.names.resize((toc.names.size() + 15) & ~std::size_t(15));
    sandloader::Bytes result(static_cast<std::size_t>(sandloader::align_sector(sandloader::encode_toc(toc).size())));
    for (std::size_t i = 0; i < files.size(); ++i) {
        toc.entries[i + 1].blocks = static_cast<std::uint32_t>(result.size() / 512);
        result.insert(result.end(), files[i].second.begin(), files[i].second.end());
        result.resize(static_cast<std::size_t>(sandloader::align_sector(result.size())));
    }
    auto prefix = sandloader::encode_toc(toc);
    std::copy(prefix.begin(), prefix.end(), result.begin());
    return result;
}
// OPEN archive with nested folders ("common/data/visualsettings.dat"); breadth-first, children sorted by name.
inline sandloader::Bytes tree_fixture(const std::vector<std::pair<std::string, sandloader::Bytes>>& files) {
    struct Folder {
        std::map<std::string, Folder> folders;
        std::map<std::string, const sandloader::Bytes*> files;
    };
    Folder top;
    for (const auto& [path, bytes] : files) {
        auto* folder = &top;
        std::size_t start = 0;
        for (auto slash = path.find('/'); slash != std::string::npos; start = slash + 1, slash = path.find('/', start))
            folder = &folder->folders[path.substr(start, slash - start)];
        folder->files[path.substr(start)] = &bytes;
    }
    sandloader::Toc toc;
    toc.names = {0};
    sandloader::Entry root;
    root.kind = sandloader::EntryKind::directory;
    toc.entries.push_back(root);
    std::vector<std::pair<const Folder*, std::size_t>> queue{{&top, 0}};
    std::vector<std::pair<std::size_t, const sandloader::Bytes*>> payloads;
    for (std::size_t next = 0; next < queue.size(); ++next) {
        auto [folder, index] = queue[next];
        std::map<std::string, std::pair<const Folder*, const sandloader::Bytes*>> children;
        for (const auto& [name, child] : folder->folders) children[name] = {&child, nullptr};
        for (const auto& [name, bytes] : folder->files) children[name] = {nullptr, bytes};
        toc.entries[index].first = static_cast<std::uint32_t>(toc.entries.size());
        toc.entries[index].count = static_cast<std::uint32_t>(children.size());
        for (const auto& [name, child] : children) {
            sandloader::Entry e;
            e.name = static_cast<std::uint32_t>(toc.names.size());
            toc.names.insert(toc.names.end(), name.begin(), name.end());
            toc.names.push_back(0);
            if (child.first) {
                e.kind = sandloader::EntryKind::directory;
                queue.push_back({child.first, toc.entries.size()});
            } else {
                e.size = static_cast<std::uint32_t>(child.second->size());
                payloads.push_back({toc.entries.size(), child.second});
            }
            toc.entries.push_back(e);
        }
    }
    toc.names.resize((toc.names.size() + 15) & ~std::size_t(15));
    sandloader::Bytes result(static_cast<std::size_t>(sandloader::align_sector(sandloader::encode_toc(toc).size())));
    for (const auto& [index, bytes] : payloads) {
        toc.entries[index].blocks = static_cast<std::uint32_t>(result.size() / 512);
        result.insert(result.end(), bytes->begin(), bytes->end());
        result.resize(static_cast<std::size_t>(sandloader::align_sector(result.size())));
    }
    auto prefix = sandloader::encode_toc(toc);
    std::copy(prefix.begin(), prefix.end(), result.begin());
    return result;
}
inline sandloader::Bytes update_fixture(std::string_view dlc, std::string_view config) {
    sandloader::Toc toc;
    const char names[] = "\0common\0data\0dlclist.xml\0gameconfig.xml\0watch.bin\0";
    toc.names.assign(names, names + sizeof(names));
    toc.names.resize(64);
    for (auto [name, first, count] : {std::array{0u, 1u, 1u}, {1u, 2u, 1u}, {8u, 3u, 3u}}) {
        sandloader::Entry e;
        e.kind = sandloader::EntryKind::directory;
        e.name = name;
        e.first = first;
        e.count = count;
        toc.entries.push_back(e);
    }
    sandloader::Bytes bytes(2048);
    unsigned block = 1;
    for (auto [name, content] : {std::pair{13u, dlc}, {25u, config}, {40u, std::string_view("O")}}) {
        if (content.size() > 512) throw std::runtime_error("XML fixture exceeds sector");
        sandloader::Entry e;
        e.name = name;
        e.blocks = block++;
        e.size = static_cast<std::uint32_t>(content.size());
        toc.entries.push_back(e);
        std::copy(content.begin(), content.end(), bytes.begin() + e.offset());
    }
    auto prefix = sandloader::encode_toc(toc);
    std::copy(prefix.begin(), prefix.end(), bytes.begin());
    return bytes;
}
inline sandloader::Bytes materialize(const sandloader::Bytes& disk, const sandloader::ArchivePatch& patch) {
    auto result = disk;
    auto size = std::max<std::uint64_t>(disk.size(), patch.virtual_size);
    for (const auto& span : patch.spans) size = std::max<std::uint64_t>(size, span.offset + span.bytes.size());
    result.resize(static_cast<std::size_t>(size));
    sandloader::overlay_read(patch, 0, result, disk.size());
    return result;
}
