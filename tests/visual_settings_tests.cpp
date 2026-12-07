#include "fixtures.hpp"
#include "sandloader/visual_settings.hpp"
#include <iostream>
#include <random>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
int main() {
    try {
        bool failed = false;
        auto root =
            sandloader::fs::temp_directory_path() / ("sandloader-live-" + std::to_string(std::random_device{}()));
        auto ini = root / "SandLoader.ini";
        std::string original =
            "; keep comment\r\n[General]\r\nThing=42\r\n[Mod:Alpha]\r\nPriority=123\r\nVisualSettingsEnabled=0\r\n"
            "[Mod:Zulu]\r\nVisualSettingsEnabled=0\r\n";
        write_file(ini, sandloader::Bytes(original.begin(), original.end()));
        sandloader::ModPackage package;
        package.id = package.name = "Alpha";
        package.root = root / "SandLoader/mods/Alpha";
        package.enabled = false;
        sandloader::persist_mod_enabled(ini, package);
        wchar_t value[8]{};
        CHECK(GetPrivateProfileIntW(L"Mod:Alpha", L"Enabled", 9, ini.c_str()) == 0);
        CHECK(GetPrivateProfileIntW(L"Mod:Alpha", L"Priority", 0, ini.c_str()) == 123);
        CHECK(GetPrivateProfileIntW(L"General", L"Thing", 0, ini.c_str()) == 42);
        // The saved section drops the obsolete switch; other sections are not rewritten.
        CHECK(!GetPrivateProfileStringW(L"Mod:Alpha", L"VisualSettingsEnabled", L"", value, 8, ini.c_str()));
        CHECK(GetPrivateProfileIntW(L"Mod:Zulu", L"VisualSettingsEnabled", 9, ini.c_str()) == 0);
        package.enabled = true;
        sandloader::persist_mod_enabled(ini, package);
        CHECK(GetPrivateProfileIntW(L"Mod:Alpha", L"Enabled", 9, ini.c_str()) == 1);
        auto lock = CreateFileW(ini.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(lock != INVALID_HANDLE_VALUE);
        failed = false;
        package.enabled = false;
        try {
            sandloader::persist_mod_enabled(ini, package);
        } catch (...) { failed = true; }
        CloseHandle(lock);
        CHECK(failed && GetPrivateProfileIntW(L"Mod:Alpha", L"Enabled", 9, ini.c_str()) == 1);
        package.root = root / "SandLoader/mods/Bad]";
        failed = false;
        try {
            sandloader::persist_mod_enabled(ini, package);
        } catch (...) { failed = true; }
        CHECK(failed);
        std::error_code ec;
        sandloader::fs::remove_all(root, ec);
        std::cout << "Mod Enabled persistence tests passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
