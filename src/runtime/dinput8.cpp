// dinput8.dll of BuildSwap: starts the mod together with the game.
//
// DarkSoulsII.exe imports DirectInput8Create from DINPUT8.dll, and Windows looks
// for that file in the game folder first. This DLL is loaded before the game's own
// code runs. It does three things:
//   1. keeps the game offline (network_block.hpp);
//   2. passes DirectInput8Create to the system dinput8.dll;
//   3. loads BuildSwap\BuildSwap.dll once the exact EXE is verified and the game
//      runs its own window and GameManager.
// It changes no game code, files or saves.
//
// If the player already has Mod Engine, the installer leaves its dinput8.dll alone
// and copies this same file as BuildSwapLoader.dll, the target of Mod Engine's
// chainDInput8DLLPath. Mod Engine loads one chain DLL only, so a ds2s_memfix.dll
// that was there before is loaded from here.
#include "game_version.hpp"
#include "network_block.hpp"
#include <cstdint>
#include <cwchar>
#include <string>

namespace {
HMODULE own_module = nullptr;
bool offline = false;
constexpr std::uintptr_t GameManager = 0x16148f0;  // valid only for the verified EXE

std::wstring module_path(HMODULE module) {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size())));
    return path;
}

std::wstring folder_of(const std::wstring& path) { return path.substr(0, path.find_last_of(L'\\') + 1); }

BOOL CALLBACK find_window(HWND window, LPARAM found) {
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    RECT area{};
    if (pid == GetCurrentProcessId() && IsWindowVisible(window) && !GetWindow(window, GW_OWNER) &&
        GetClientRect(window, &area) && area.right >= 320 && area.bottom >= 240) {
        *reinterpret_cast<bool*>(found) = true;
        return FALSE;
    }
    return TRUE;
}

bool game_started(std::uintptr_t base) {
    std::uintptr_t manager = 0;
    SIZE_T copied = 0;
    if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(base + GameManager),
                           &manager, sizeof manager, &copied) || copied != sizeof manager || !manager)
        return false;
    bool window = false;
    EnumWindows(find_window, reinterpret_cast<LPARAM>(&window));
    return window;
}

DWORD WINAPI load_mod(void*) {
    using ds2build::runtime::show_refusal;
    if (!offline) {
        show_refusal(L"Не удалось отключить сеть, а мод работает только офлайн. Закройте игру и не заходите в сеть "
                     L"персонажами с модом. Возможно, мешает антивирус или другая программа.",
                     L"The network could not be blocked, and the mod works offline only. Close the game and do not go "
                     L"online with modded characters. An antivirus or another program may interfere.");
        return 0;
    }
    if (ds2build::runtime::hash_file(module_path(nullptr).c_str()) != ds2build::runtime::SupportedGameHash) {
        show_refusal(L"Эта версия DarkSoulsII.exe не поддерживается. Нужна Steam-версия Scholar of the First Sin, "
                     L"сборка 9527516. После обновления игры дождитесь новой версии мода и не прокачивайте персонажа.",
                     L"This DarkSoulsII.exe is not supported. The Steam version of Scholar of the First Sin, "
                     L"build 9527516, is required. After a game update wait for a new mod version and do not level up.");
        return 0;
    }
    const auto mod = folder_of(module_path(own_module)) + L"BuildSwap\\BuildSwap.dll";
    if (GetFileAttributesW(mod.c_str()) == INVALID_FILE_ATTRIBUTES) {
        show_refusal(L"Не найден файл BuildSwap\\BuildSwap.dll в папке игры. Переустановите мод.",
                     L"BuildSwap\\BuildSwap.dll is missing from the game folder. Reinstall the mod.");
        return 0;
    }
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    // Two continuous seconds of a running game.
    for (int stable = 0; stable < 10; Sleep(200)) {
        if (GetModuleHandleW(L"BuildSwap.dll")) return 0;  // connected by StartBuildSwap.exe
        stable = game_started(base) ? stable + 1 : 0;
    }
    if (!GetModuleHandleW(L"BuildSwap.dll") && !LoadLibraryW(mod.c_str()))
        show_refusal(L"Windows не смогла загрузить BuildSwap.dll. Проверьте карантин антивируса и переустановите мод.",
                     L"Windows could not load BuildSwap.dll. Check the antivirus quarantine and reinstall the mod.");
    return 0;
}
}  // namespace

extern "C" __declspec(dllexport) HRESULT WINAPI DirectInput8Create(
    HINSTANCE instance, DWORD version, const GUID& interface_id, void** out, void* outer) {
    using Create = HRESULT(WINAPI*)(HINSTANCE, DWORD, const GUID&, void**, void*);
    // The full path keeps Windows from returning the dinput8.dll of the game folder.
    static const Create create = [] {
        wchar_t folder[MAX_PATH]{};
        const UINT length = GetSystemDirectoryW(folder, MAX_PATH);
        const HMODULE library = length && length < MAX_PATH
            ? LoadLibraryW((std::wstring(folder) + L"\\dinput8.dll").c_str()) : nullptr;
        return library ? reinterpret_cast<Create>(reinterpret_cast<void*>(
            GetProcAddress(library, "DirectInput8Create"))) : nullptr;
    }();
    return create ? create(instance, version, interface_id, out, outer) : E_FAIL;
}

// The installer recognizes our DLL by this export name whatever the file is called.
extern "C" __declspec(dllexport) const char* BuildSwapLoaderVersion() { return ds2build::runtime::Version; }

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        own_module = instance;
        DisableThreadLibraryCalls(instance);
        offline = ds2build::runtime::block_network();
        const auto path = module_path(instance);
        const auto folder = folder_of(path);
        if (_wcsicmp(path.c_str() + folder.size(), L"dinput8.dll") != 0) {
            // It enlarges the game's heaps, so it must load before the game creates them.
            const auto memfix = folder + L"ds2s_memfix.dll";
            if (GetFileAttributesW(memfix.c_str()) != INVALID_FILE_ATTRIBUTES) LoadLibraryW(memfix.c_str());
        }
        if (HANDLE worker = CreateThread(nullptr, 0, load_mod, nullptr, 0, nullptr)) CloseHandle(worker);
    }
    return TRUE;
}
