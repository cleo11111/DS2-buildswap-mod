// BuildSwapLoader.dll: Mod Engine's chainDInput8DLLPath target.
//
// Mod Engine (dinput8.dll 54D63471) LoadLibrary's one chain DLL and takes its
// DirectInput8Create. This DLL statically imports ds2s_memfix.dll, so Windows
// loads the memory fix in that same LoadLibrary call, just as Mod Engine would.
// If either DLL is missing the call fails and Mod Engine falls back to the
// system dinput8.dll. DirectInput8Create is passed to memfix unchanged.
//
// A worker then loads BuildSwap\BuildSwap.dll only after the exact EXE is
// verified and the game runs its own window and GameManager (the same moment
// the manual injector StartBuildSwap.exe waits for). Nothing is patched here.
#include "game_version.hpp"
#include <cstdint>

extern "C" __declspec(dllimport) HRESULT WINAPI DirectInput8Create(
    HINSTANCE, DWORD, const GUID&, void**, void*);

extern "C" HRESULT WINAPI BuildSwapDirectInput8Create(
    HINSTANCE instance, DWORD version, const GUID& interface_id, void** out, void* outer) {
    return DirectInput8Create(instance, version, interface_id, out, outer);
}
// Export under the name Mod Engine asks for; the local symbol is the import.
__asm__(".section .drectve\n\t.ascii \" -export:DirectInput8Create=BuildSwapDirectInput8Create\"\n\t.text\n");

namespace {
HMODULE own_module = nullptr;
constexpr std::uintptr_t GameManager = 0x16148f0;  // valid only for the verified EXE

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
    static wchar_t game[32768], own[32768];
    if (!GetModuleFileNameW(nullptr, game, 32768) || !GetModuleFileNameW(own_module, own, 32768)) return 0;
    if (ds2build::runtime::hash_file(game) != ds2build::runtime::SupportedGameHash) {
        show_refusal(L"Эта версия DarkSoulsII.exe не поддерживается. Нужна Steam-версия Scholar of the First Sin, "
                     L"сборка 9527516. После обновления игры дождитесь новой версии мода и не прокачивайте персонажа.",
                     L"This DarkSoulsII.exe is not supported. The Steam version of Scholar of the First Sin, "
                     L"build 9527516, is required. After a game update wait for a new mod version and do not level up.");
        return 0;
    }
    std::wstring game_folder(game), folder(own);
    game_folder.resize(game_folder.find_last_of(L'\\') + 1);
    folder.resize(folder.find_last_of(L'\\') + 1);
    if (GetPrivateProfileIntW(L"online", L"blockNetworkAccess", 0, (game_folder + L"modengine.ini").c_str()) != 1) {
        show_refusal(L"Мод работает только офлайн. Верните blockNetworkAccess=1 в modengine.ini.",
                     L"The mod works offline only. Set blockNetworkAccess=1 in modengine.ini.");
        return 0;
    }
    const auto mod = folder + L"BuildSwap\\BuildSwap.dll";
    if (GetFileAttributesW(mod.c_str()) == INVALID_FILE_ATTRIBUTES) {
        show_refusal(L"Не найден файл BuildSwap\\BuildSwap.dll в папке игры. Переустановите мод.",
                     L"BuildSwap\\BuildSwap.dll is missing from the game folder. Reinstall the mod.");
        return 0;
    }
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    // Two continuous seconds of a running game; the old loader waited similarly.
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

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        own_module = instance;
        DisableThreadLibraryCalls(instance);
        HANDLE worker = CreateThread(nullptr, 0, load_mod, nullptr, 0, nullptr);
        if (worker) CloseHandle(worker);
    }
    return TRUE;
}
