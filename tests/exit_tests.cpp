#include <windows.h>
#include "import_probe.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)

std::filesystem::path marker;
decltype(&TerminateProcess) original_terminate = nullptr;
bool fail_termination = false;
BOOL WINAPI observe_terminate(HANDLE process, UINT code) {
    std::ofstream output(marker, std::ios::trunc);
    output << (process == GetCurrentProcess()) << ' ' << code;
    output.close();
    return fail_termination ? FALSE : original_terminate(process, code);
}
int wmain(int argc, wchar_t** argv) {
    try {
        CHECK(argc == 2 || argc == 3);
        wchar_t path[32768]{};
        CHECK(GetModuleFileNameW(nullptr, path, 32768));
        auto executable = std::filesystem::path(path);
        marker = executable.parent_path() / "exit-observed.txt";
        if (argc == 3) {
            CHECK(std::wstring_view(argv[2]) == L"terminate" || std::wstring_view(argv[2]) == L"fallback");
            fail_termination = std::wstring_view(argv[2]) == L"fallback";
            auto dll = LoadLibraryW(argv[1]);
            CHECK(dll);
            ImportProbe probe(dll, "TerminateProcess");
            original_terminate = reinterpret_cast<decltype(original_terminate)>(probe.original);
            probe.replace(reinterpret_cast<void*>(&observe_terminate));
            ExitProcess(77);
        }
        for (auto mode : {L"terminate", L"fallback"}) {
            std::filesystem::remove(marker);
            std::wstring command = L"\"" + executable.wstring() + L"\" \"" + argv[1] + L"\" " + mode;
            STARTUPINFOW startup{};
            startup.cb = sizeof(startup);
            PROCESS_INFORMATION child{};
            CHECK(CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                                 nullptr, &startup, &child));
            CloseHandle(child.hThread);
            auto waited = WaitForSingleObject(child.hProcess, 10000);
            if (waited != WAIT_OBJECT_0) {
                TerminateProcess(child.hProcess, 1);
                WaitForSingleObject(child.hProcess, 1000);
            }
            DWORD code = 0;
            auto queried = GetExitCodeProcess(child.hProcess, &code);
            CloseHandle(child.hProcess);
            CHECK(waited == WAIT_OBJECT_0 && queried && code == 77);
            std::ifstream input(marker);
            bool own_process = false;
            unsigned forwarded = 0;
            CHECK(input >> own_process >> forwarded);
            CHECK(own_process && forwarded == 77);
        }
        std::cout << "ExitProcess self-termination and fallback preserve the requested exit code\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
