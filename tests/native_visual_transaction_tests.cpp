#include "game/native_visual_transaction.cpp"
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
    } catch (...) { return true; }
}
void run() {
    for (bool fail_tables : {false, true}) {
        bool gate = false, retired = false, loaded = false, rollback_ready = false;
        bool routes = false, tables = false, resumed = false;
        unsigned staged = 0, cleaned = 0;
        sandloader::VisualTransaction transaction{[&] { return gate; },
                                                  [&] { return retired; },
                                                  [&] { ++staged; },
                                                  [&] { routes = true; },
                                                  [&] { return loaded; },
                                                  [&] {
                                                      tables = true;
                                                      if (fail_tables) throw std::runtime_error("table failure");
                                                  },
                                                  [&] { tables = false; },
                                                  [&] { routes = false; },
                                                  [&] { return rollback_ready; },
                                                  [&] { ++cleaned; },
                                                  [&] { resumed = true; }};
        CHECK(!transaction.apply() && !staged && !routes);
        gate = true;
        CHECK(!transaction.apply() && !staged);
        retired = true;
        CHECK(!transaction.apply() && staged == 1 && routes && !tables);
        loaded = true;
        if (fail_tables)
            CHECK(rejects([&] { transaction.apply(); }) && tables);
        else
            CHECK(transaction.apply() && tables && transaction.apply());
        CHECK(rejects([&] { transaction.finish(); }) == fail_tables);
        if (!fail_tables) {
            CHECK(resumed && cleaned == 1);
            transaction.finish();
            CHECK(cleaned == 1);
            continue;
        }
        CHECK(!transaction.rollback() && !tables && !routes && !resumed);
        rollback_ready = true;
        CHECK(transaction.rollback());
        transaction.finish();
        CHECK(resumed && cleaned == 1);
    }
    {
        bool restore_ready = false;
        unsigned cleanup = 0, resumes = 0;
        sandloader::VisualTransaction transaction{[] { return true; },
                                                  [] { return true; },
                                                  [] { throw std::runtime_error("staging failure"); },
                                                  [] {},
                                                  [] { return true; },
                                                  [] {},
                                                  [] {},
                                                  [] {},
                                                  [&] { return restore_ready; },
                                                  [&] { ++cleanup; },
                                                  [&] { ++resumes; }};
        CHECK(rejects([&] { transaction.apply(); }));
        CHECK(!transaction.rollback() && !cleanup && !resumes);
        restore_ready = true;
        CHECK(transaction.rollback());
        transaction.finish();
        CHECK(cleanup == 1 && resumes == 1);
    }
    for (bool persistence_failed : {false, true}) {
        bool routes = false, tables = false, resume_failure = true;
        unsigned cleanup = 0, resumes = 0;
        sandloader::VisualTransaction transaction{[] { return true; },
                                                  [] { return true; },
                                                  [] {},
                                                  [&] { routes = true; },
                                                  [] { return true; },
                                                  [&] { tables = true; },
                                                  [&] { tables = false; },
                                                  [&] { routes = false; },
                                                  [] { return true; },
                                                  [&] { ++cleanup; },
                                                  [&] {
                                                      ++resumes;
                                                      if (resume_failure) throw std::runtime_error("resume failed");
                                                  }};
        CHECK(transaction.apply() && routes && tables);
        if (persistence_failed) CHECK(transaction.rollback() && !routes && !tables);
        CHECK(rejects([&] { transaction.finish(); }) && cleanup == 1 && resumes == 1);
        CHECK(rejects([&] { transaction.rollback(); }));
        resume_failure = false;
        transaction.finish();
        CHECK(cleanup == 1 && resumes == 2);
        transaction.finish();
        CHECK(cleanup == 1 && resumes == 2);
        CHECK(routes == !persistence_failed && tables == !persistence_failed);
    }
}
}  // namespace
int main() {
    try {
        run();
        std::cout << "Visual transaction ordering, deferred loading, failure rollback and retirement passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
