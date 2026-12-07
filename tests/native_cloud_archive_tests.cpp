#include "game/native_cloud_archive.cpp"
#include <iostream>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
namespace {
void run() {
    for (unsigned status = 0; status < 4; ++status)
        CHECK(sandloader::archive_header_idle({0x80000007, status, 1, true}, 7) == (status <= 1));
    CHECK(!sandloader::archive_header_idle({0x80000007, 5, 1, true}, 7));
    bool invalid_handle = false;
    try {
        sandloader::archive_header_idle({0x80000008, 1, 1, true}, 7);
    } catch (...) { invalid_handle = true; }
    CHECK(invalid_handle);
    bool drained = false, loaded = false, cancelled = false;
    bool archive = false, models = false, requested = false;
    unsigned restores = 0;
    int fail = 0;
    sandloader::CloudArchiveSwitch change{[&] { return drained; },
                                          [&](bool next) {
                                              archive = next;
                                              if (fail == 1) throw std::runtime_error("archive failure");
                                          },
                                          [&](bool next) {
                                              requested = next;
                                              loaded = false;
                                              if (fail == 2) throw std::runtime_error("request failure");
                                          },
                                          [&] { return loaded; },
                                          [&](bool next) {
                                              models = next;
                                              if (fail == 3) throw std::runtime_error("model failure");
                                          },
                                          [&] { return cancelled; },
                                          [&] { ++restores; }};
    CHECK(!change.retire() && !archive && !requested);
    CHECK(!change.apply() && !archive && !requested);
    drained = true;
    CHECK(!change.apply() && archive && requested && !models);
    loaded = true;
    CHECK(change.apply() && models);
    CHECK(change.apply());
    CHECK(!change.rollback() && archive && models);
    cancelled = true;
    CHECK(!change.rollback() && !archive && !models && !requested);
    loaded = true;
    CHECK(change.rollback() && restores == 1);
    CHECK(change.rollback() && restores == 1);
    bool rejected = false;
    try {
        change.apply();
    } catch (...) { rejected = true; }
    CHECK(rejected);
    for (int failure = 1; failure <= 3; ++failure) {
        bool waiting = false;
        archive = false;
        models = false;
        restores = 0;
        sandloader::CloudArchiveSwitch broken{[] { return true; },
                                              [&](bool next) {
                                                  archive = next;
                                                  if (next && failure == 1) throw std::runtime_error("archive failure");
                                              },
                                              [&](bool next) {
                                                  waiting = !next;
                                                  if (next && failure == 2) throw std::runtime_error("request failure");
                                              },
                                              [&] { return !waiting; },
                                              [&](bool next) {
                                                  models = next;
                                                  if (next && failure == 3) throw std::runtime_error("model failure");
                                              },
                                              [] { return true; },
                                              [&] { ++restores; }};
        rejected = false;
        try {
            broken.apply();
        } catch (...) { rejected = true; }
        CHECK(rejected);
        CHECK(!broken.rollback() && !archive && !models && waiting);
        waiting = false;
        CHECK(broken.rollback() && restores == 1);
    }
    {
        unsigned calls = 0;
        sandloader::CloudArchiveSwitch untouched{[&] {
                                                     ++calls;
                                                     return true;
                                                 },
                                                 [&](bool) { ++calls; },
                                                 [&](bool) { ++calls; },
                                                 [&] {
                                                     ++calls;
                                                     return true;
                                                 },
                                                 [&](bool) { ++calls; },
                                                 [&] {
                                                     ++calls;
                                                     return true;
                                                 },
                                                 [&] { ++calls; }};
        CHECK(untouched.rollback() && !calls);
    }
    {
        unsigned loads = 0, cancels = 0, restores = 0;
        bool drain_ready = false, restore_failure = true;
        sandloader::CloudArchiveSwitch pending{[&] { return drain_ready; },
                                               [](bool) {},
                                               [&](bool) { ++loads; },
                                               [] { return true; },
                                               [](bool) {},
                                               [&] {
                                                   ++cancels;
                                                   return true;
                                               },
                                               [&] {
                                                   ++restores;
                                                   if (restore_failure) throw std::runtime_error("restoration failed");
                                               }};
        CHECK(!pending.apply());  // Some original resources can unload before the whole set drains.
        CHECK(!pending.rollback() && loads == 0);
        drain_ready = true;
        bool rejected = false;
        try {
            pending.rollback();
        } catch (...) { rejected = true; }
        CHECK(rejected && loads == 1 && restores == 1);
        restore_failure = false;
        CHECK(pending.rollback() && loads == 2 && restores == 2 && cancels == 3);
    }
}
}  // namespace
int main() {
    try {
        run();
        std::cout << "Cloud archive/type sequencing and rollback tests passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
