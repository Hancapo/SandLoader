#include "sandloader/visual_settings.hpp"
#include "sandloader/settings.hpp"
#include <windows.h>
#include <stdexcept>

namespace sandloader {
void persist_mod_enabled(const fs::path& ini, const ModPackage& package) {
    if (package.root.filename().wstring().find_first_of(L"[]\r\n") == std::wstring::npos) {
        wchar_t temp[MAX_PATH]{};
        if (!GetTempFileNameW(ini.parent_path().c_str(), L"snd", 0, temp))
            throw std::runtime_error("cannot stage SandLoader.ini");
        struct Cleanup {
            const wchar_t* path;
            ~Cleanup() { DeleteFileW(path); }
        } cleanup{temp};
        if (fs::exists(ini) && !CopyFileW(ini.c_str(), temp, FALSE))
            throw std::runtime_error("cannot copy SandLoader.ini");
        auto section = L"Mod:" + package.root.filename().wstring();
        if (!WritePrivateProfileStringW(section.c_str(), L"Enabled", package.enabled ? L"1" : L"0", temp))
            throw std::runtime_error("cannot write SandLoader.ini");
        // Deleting an absent key succeeds; the stale switch would otherwise look meaningful to users.
        WritePrivateProfileStringW(section.c_str(), settings::obsolete_mod_key, nullptr, temp);
        WritePrivateProfileStringW(nullptr, nullptr, nullptr, temp);
        wchar_t stale[2]{};
        if (GetPrivateProfileIntW(section.c_str(), L"Enabled", 2, temp) != (package.enabled ? 1u : 0u) ||
            GetPrivateProfileStringW(section.c_str(), settings::obsolete_mod_key, L"", stale, 2, temp))
            throw std::runtime_error("could not verify the saved mod enabled state");
        if (!MoveFileExW(temp, ini.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("cannot replace SandLoader.ini; previous configuration retained");
        WritePrivateProfileStringW(nullptr, nullptr, nullptr, ini.c_str());
    } else
        throw std::runtime_error("invalid package INI section");
}
}  // namespace sandloader
