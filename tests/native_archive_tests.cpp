#include "game/native_archive.cpp"
#include <iostream>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
namespace {
template <class F>
bool rejects(F f) {
    try {
        f();
        return false;
    } catch (const std::exception&) { return true; }
}
void registration() {
    using namespace sandloader;
    std::map<std::string, unsigned> ids{{"one.ydr", 10}, {"removed.ytd", 11}};
    std::map<unsigned, std::string> names{{10, "one.ydr"}, {11, "removed.ytd"}};
    auto registered = ids;
    registered["new.ydr"] = 12;
    std::map<unsigned, unsigned> handles{{10, 0x30001}, {11, 0}, {12, 0x30002}};
    std::vector<RegisteredArchiveFile> next{{"one.ydr", 1}, {"new.ydr", 2}}, old{{"one.ydr", 1}, {"removed.ytd", 2}};
    auto verify = [&](bool desired) {
        verify_archive_files(
            3, desired ? next : old, ids, names, true,
            [&](std::string_view name) {
                auto found = registered.find(std::string(name));
                return StreamingFileBinding{true, found == registered.end() ? UINT32_MAX : found->second};
            },
            [&](unsigned index) { return StreamingState{handles[index]}; });
    };
    handles[12] = 0;
    CHECK(rejects([&] { verify(true); }) && ids.size() == 2);
    handles[12] = 0x30002;
    registered["one.ydr"] = 13;
    CHECK(rejects([&] { verify(true); }));
    registered["one.ydr"] = 10;
    registered.erase("removed.ytd");
    CHECK(rejects([&] { verify(true); }));
    registered["removed.ytd"] = 11;
    registered["new.ydr"] = 11;
    handles[11] = 0x30002;
    CHECK(rejects([&] { verify(true); }));
    registered["new.ydr"] = 12;
    handles[11] = 0;
    verify(true);
    CHECK(ids.at("new.ydr") == 12);
    handles[11] = 0x30002;
    handles[12] = 0;
    verify(false);
    CHECK(ids.at("removed.ytd") == 11 && ids.at("new.ydr") == 12);
}
void closing() {
    using namespace sandloader;
    ArchiveRecord record{};
    record.name = 1;
    record.handle = 5;
    record.requests = 2;
    record.flags = 6;
    record.initialized = 1;
    record.raw_header = &record;
    record.device = &record;
    record.timestamp = 10;
    unsigned status = 1, calls = 0, shutdowns = 0;
    std::vector<ArchiveRecord*> locked{&record};
    auto view = [&] { return ArchiveRecordView{&record, 0x80000003, status}; };
    auto close = [&] {
        ++calls;
        if (record.flags & 2) {
            --record.requests;
            record.flags &= ~2;
            locked.clear();
        }
        if (record.flags & 4) {
            --record.requests;
            record.flags |= 8;
        }
        record.handle = UINT64_MAX;
        record.initialized = 0;
        record.raw_header = nullptr;
        record.device = nullptr;
        record.timestamp = 0;
        status = 0;
    };
    auto shutdown = [&] { ++shutdowns; };
    auto invalid = record;
    record.requests = 3;
    CHECK(rejects([&] { close_archive_record(view, 3, locked, close, shutdown); }) && !calls);
    record = invalid;
    locked.clear();
    CHECK(rejects([&] { close_archive_record(view, 3, locked, close, shutdown); }) && !calls);
    locked = {&record};
    close_archive_record(view, 3, locked, close, shutdown);
    CHECK(record.requests == 0 && record.flags == 12 && archive_closed(view(), 3));
    record.handle = 6;
    record.device = &record;
    record.timestamp = 20;
    close_archive_record(view, 3, locked, close, shutdown);
    CHECK(record.requests == 0 && record.flags == 12 &&
          calls == 2);  // Already released user ref is not decremented again.
    record.device = &record;
    record.timestamp = 20;
    close_archive_record(view, 3, locked, [] {}, shutdown);
    CHECK(shutdowns == 1 && archive_closed(view(), 3));
    CHECK(rejects(
        [&] { close_archive_record(view, 3, locked, [] { throw std::runtime_error("close failed"); }, shutdown); }));
    CHECK(record.flags == 12 && !record.requests);
}
void switching() {
    using namespace sandloader;
    bool source = false, loaded = false, refused = false;
    int closes = 0, fail_open = 0;
    ArchiveSwitch change(
        [&] {
            if (refused) throw std::runtime_error("busy");
        },
        [&] {
            ++closes;
            loaded = false;
        },
        [&](bool next) { source = next; },
        [&](bool next) {
            CHECK(source == next);
            if (fail_open) {
                --fail_open;
                throw std::runtime_error("open failed");
            }
            loaded = true;
        });
    refused = true;
    CHECK(rejects([&] { change.set(true); }) && !closes && !source);
    refused = false;
    change.set(true);
    CHECK(source && loaded && closes == 1);
    change.set(true);
    CHECK(closes == 1);
    change.set(false);
    CHECK(!source && loaded && closes == 2);
    fail_open = 1;
    CHECK(rejects([&] { change.set(true); }));
    CHECK(!source && loaded && closes == 4);  // Recovery reopens the prior source.
    change.set(true);
    fail_open = 1;
    CHECK(rejects([&] { change.set(false); }));
    CHECK(source && loaded);  // Failed disable leaves the previously enabled source.
    fail_open = 2;
    CHECK(rejects([&] { change.set(false); }));
    CHECK(!loaded);
    change.set(false);
    CHECK(!source && loaded);  // A failed recovery can be retried after the cause is resolved.
}
void run() {
    using namespace sandloader;
    Toc toc;
    toc.entries.resize(4);
    toc.names = {'\0', 'd', 'i', 'r', '\0', 'a', '.', 'y', 'd', 'r', '\0', 'b', '.', 'y', 't', 'd', '\0'};
    toc.entries[0].kind = EntryKind::directory;
    toc.entries[0].first = 1;
    toc.entries[0].count = 2;
    toc.entries[1].kind = EntryKind::directory;
    toc.entries[1].name = 1;
    toc.entries[1].first = 3;
    toc.entries[1].count = 1;
    toc.entries[2].name = 5;
    toc.entries[3].name = 11;
    CHECK((toc.paths() == std::vector<std::string>{"", "dir", "a.ydr", "dir/b.ytd"}));
    toc.entries[1].first = 0;
    CHECK(rejects([&] { toc.paths(); }));
    ArchiveRecord record{};
    record.name = 7;
    record.mapped_name = 11;
    record.offset = 4096;
    record.streamer_handle = 0x12340002;
    record.collection = reinterpret_cast<void*>(0x12340000);
    record.handle = UINT64_MAX;
    ArchiveSource source{22, 0x00000075, 0};
    unsigned flags = 0x08000000, handle = 0x80000003;
    bool members_idle = true;
    ArchiveSourceChange change(&record, 3, source,
                               [&] { return ArchiveRecordView{&record, handle, flags, members_idle}; });
    auto unchanged = record;
    auto fails = [&](auto corrupt) {
        record = unchanged;
        corrupt();
        auto expected = record;
        CHECK(rejects([&] { change.commit(); }));
        CHECK(!std::memcmp(&record, &expected, sizeof(record)));
    };
    fails([&] { record.requests = 1; });
    fails([&] { record.initialized = 1; });
    fails([&] { record.queued = 1; });
    fails([&] { record.raw_header = &record; });
    fails([&] { record.handle = 12; });
    fails([&] { record.device = &record; });
    fails([&] { record.timestamp = 1; });
    fails([&] { record.name = 8; });
    fails([&] { record.collection = nullptr; });
    fails([&] { record.mapped_name = 13; });
    fails([&] { flags = 3; });
    flags = 0x08000000;
    fails([&] { flags = 0x08010000; });
    flags = 0x08000000;
    fails([&] { handle = 0x80000004; });
    handle = 0x80000003;
    fails([&] { members_idle = false; });
    members_idle = true;
    record = unchanged;
    change.commit();
    CHECK(record.name == 7 && record.collection == unchanged.collection && record.mapped_name == 22 &&
          record.streamer_handle == 0x75 && record.offset == 0);
    change.commit();
    CHECK(record.mapped_name == 22);
    record.initialized = 1;
    CHECK(rejects([&] { change.rollback(); }) && record.mapped_name == 22);
    record.initialized = 0;
    change.rollback();
    CHECK(!std::memcmp(&record, &unchanged, sizeof(record)));
    change.rollback();
    change.commit();
    change.rollback();
    CHECK(!std::memcmp(&record, &unchanged, sizeof(record)));
    ArchiveRecord replacement = record;
    ArchiveSourceChange moved(&record, 3, source, [&] { return ArchiveRecordView{&replacement, handle, flags}; });
    CHECK(rejects([&] { moved.commit(); }));
    CHECK(rejects([&] {
        ArchiveSourceChange invalid(&record, 3, {0, 1, 0}, [&] { return ArchiveRecordView{&record, handle, flags}; });
    }));
    CHECK(rejects([&] {
        ArchiveSourceChange invalid(&record, 3, {5, UINT32_MAX, 0},
                                    [&] { return ArchiveRecordView{&record, handle, flags}; });
    }));
}
}  // namespace
int main() {
    try {
        run();
        switching();
        closing();
        registration();
        std::cout << "Archive switching, resource ID/entry checks, lock accounting and rollback passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
