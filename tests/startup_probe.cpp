#include <windows.h>

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        // Keep the loader lock held while the executable loads SandLoader and opens a redirect.
        using Check = BOOL(WINAPI*)();
        auto check = reinterpret_cast<Check>(GetProcAddress(GetModuleHandleW(nullptr), "LoadSandLoaderAtStartup"));
        return check && check();
    }
    return TRUE;
}
