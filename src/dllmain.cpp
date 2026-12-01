#include "pch.h"
#include "damage/BumperDamage.h"

extern "C" __declspec(dllexport) void InitializeASI() {
    static int moduleAnchor;
    HMODULE module = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&moduleAnchor), &module)) {
        InstallBumperDamage(module);
    }
}
