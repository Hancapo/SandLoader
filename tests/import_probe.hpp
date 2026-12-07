#pragma once
#include <windows.h>
#include <string_view>
#include <stdexcept>
#include <exception>

// Only inspect trusted fixture modules already loaded by these tests.
inline void** import_slot(HMODULE module, std::string_view wanted) {
    auto base = reinterpret_cast<unsigned char*>(module);
    auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    auto descriptor = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(
        base + nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    for (; descriptor->Name; ++descriptor) {
        if (!descriptor->OriginalFirstThunk) continue;
        auto names = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + descriptor->OriginalFirstThunk);
        auto imports = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + descriptor->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++imports) {
            if (IMAGE_SNAP_BY_ORDINAL64(names->u1.Ordinal)) continue;
            auto name = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            if (std::string_view(name->Name) == wanted) return reinterpret_cast<void**>(&imports->u1.Function);
        }
    }
    return nullptr;
}
class ImportProbe {
public:
    ImportProbe(HMODULE module, std::string_view name) : slot_(import_slot(module, name)) {
        if (!slot_) throw std::runtime_error("fixture import not found");
        original = *slot_;
    }
    ImportProbe(const ImportProbe&) = delete;
    ImportProbe& operator=(const ImportProbe&) = delete;
    ~ImportProbe() {
        try {
            replace(original);
        } catch (...) { std::terminate(); }
    }
    void replace(void* target) {
        DWORD protection = 0, ignored = 0;
        if (!VirtualProtect(slot_, sizeof(void*), PAGE_READWRITE, &protection))
            throw std::runtime_error("fixture import protection failed");
        InterlockedExchangePointer(slot_, target);
        if (!VirtualProtect(slot_, sizeof(void*), protection, &ignored))
            throw std::runtime_error("fixture import protection restore failed");
    }
    void* original = nullptr;

private:
    void** slot_;
};
