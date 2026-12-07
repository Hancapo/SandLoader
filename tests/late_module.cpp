#include <windows.h>
#include <cstring>
#include <cwchar>
BOOL startup_redirect = FALSE;
BOOL read_file(LPCWSTR path, void* output, DWORD length) {
    auto file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    DWORD count = 0;
    auto ok = ReadFile(file, output, length, &count, nullptr);
    CloseHandle(file);
    return ok && count == length;
}
extern "C" __declspec(dllexport) BOOL ReadArchiveToc(LPCWSTR path, void* output) { return read_file(path, output, 48); }
extern "C" __declspec(dllexport) BOOL StartupRedirectWorked() { return startup_redirect; }
BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        wchar_t path[32768]{};
        auto length = GetModuleFileNameW(nullptr, path, 32768);
        if (!length || length >= 32768) return TRUE;
        auto slash = wcsrchr(path, L'\\');
        if (!slash || wcscpy_s(slash + 1, 32768 - static_cast<std::size_t>(slash + 1 - path), L"runtime-redirect.rpf"))
            return TRUE;
        char bytes[8]{};
        startup_redirect = read_file(path, bytes, 8) && memcmp(bytes, "REDIRECT", 8) == 0;
    }
    return TRUE;
}
