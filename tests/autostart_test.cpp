// Runs the built dinput8.dll the way the game does: this program imports
// DirectInput8Create and Winsock, so Windows loads the DLL before main().
//   autostart_test.exe game     our dinput8.dll lies next to the program
//   autostart_test.exe control  no DLL: the same checks must see an open network
//   autostart_test.exe chain    our DLL is loaded later as BuildSwapLoader.dll
#include <winsock2.h>
#include <ws2tcpip.h>
#include "../src/runtime/network_block.hpp"
#include <cstdio>
#include <string>

extern "C" __declspec(dllimport) HRESULT WINAPI DirectInput8Create(HINSTANCE, DWORD, const GUID&, void**, void*);

namespace {
using ds2build::runtime::network_blocked;
wchar_t refusal[4096];
volatile LONG refusals = 0;

// The loader refuses this program because it is not DarkSoulsII.exe. The message is
// caught here instead of being shown.
int WINAPI catch_message(HWND, LPCWSTR text, LPCWSTR, UINT) {
    lstrcpynW(refusal, text, 4096);
    InterlockedIncrement(&refusals);
    return IDOK;
}
void NTAPI before_threads(void*, DWORD reason, void*) {
    if (reason != DLL_PROCESS_ATTACH) return;
    auto* code = reinterpret_cast<unsigned char*>(reinterpret_cast<void*>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "MessageBoxW")));
    DWORD old = 0;
    if (!code || !VirtualProtect(code, 14, PAGE_EXECUTE_READWRITE, &old)) ExitProcess(90);
    const unsigned char jump[6] = {0xFF, 0x25, 0, 0, 0, 0};
    const auto target = &catch_message;
    std::memcpy(code, jump, 6);
    std::memcpy(code + 6, &target, 8);
}

int failures = 0;
void check(bool good, const char* name) {
    std::printf("%s %s\n", good ? "PASS" : "FAIL", name);
    if (!good) ++failures;
}
std::wstring folder() {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring text(path);
    return text.substr(0, text.find_last_of(L'\\') + 1);
}
bool loaded(const std::wstring& path) { return GetModuleHandleW(path.c_str()) != nullptr; }
std::wstring system_dinput() {
    wchar_t path[MAX_PATH]{};
    GetSystemDirectoryW(path, MAX_PATH);
    return std::wstring(path) + L"\\dinput8.dll";
}

bool keyboard_works(HRESULT(WINAPI* create)(HINSTANCE, DWORD, const GUID&, void**, void*)) {
    const GUID direct_input = {0xBF798031, 0x483A, 0x4DA2, {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
    const GUID keyboard = {0x6F1D2B61, 0xD5A0, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
    struct Object { void** table; };
    Object* input = nullptr;
    if (create(GetModuleHandleW(nullptr), 0x0800, direct_input, reinterpret_cast<void**>(&input), nullptr) != S_OK || !input) return false;
    using Release = ULONG(WINAPI*)(void*);
    using CreateDevice = HRESULT(WINAPI*)(void*, const GUID&, void**, void*);
    Object* device = nullptr;
    const HRESULT result = reinterpret_cast<CreateDevice>(input->table[3])(input, keyboard, reinterpret_cast<void**>(&device), nullptr);
    if (device) reinterpret_cast<Release>(device->table[2])(device);
    reinterpret_cast<Release>(input->table[2])(input);
    return result == S_OK && device;
}

// The three calls the game needs to reach a server.
void check_offline() {
    WSADATA data{};
    check(WSAStartup(MAKEWORD(2, 2), &data) == WSASYSNOTREADY, "WSAStartup of the program is refused");
    check(network_blocked(), "WSAStartup found by name is refused");
    const SOCKET opened = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    check(opened == INVALID_SOCKET && WSAGetLastError() == WSANOTINITIALISED, "no socket can be opened");
    addrinfo* found = nullptr;
    check(getaddrinfo("127.0.0.1", "80", nullptr, &found) != 0, "no address can be resolved");
}
void check_online(const char* prefix) {
    const std::string name(prefix);
    WSADATA data{};
    check(!network_blocked(), (name + "network_blocked() reports an open network").c_str());
    check(WSAStartup(MAKEWORD(2, 2), &data) == 0, (name + "WSAStartup works").c_str());
    const SOCKET opened = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    check(opened != INVALID_SOCKET, (name + "a socket opens").c_str());
    if (opened != INVALID_SOCKET) closesocket(opened);
    WSACleanup();
}
void check_refusal() {
    for (int wait = 0; wait < 100 && !refusals; ++wait) Sleep(50);
    check(refusals == 1 && std::wstring(refusal).find(L"9527516") != std::wstring::npos, "another EXE is refused with a message");
    check(!GetModuleHandleW(L"BuildSwap.dll"), "the mod is not loaded into another EXE");
}
}  // namespace

extern "C" __attribute__((section(".CRT$XLB"), used)) PIMAGE_TLS_CALLBACK test_tls_callback = before_threads;

int main(int count, char** arguments) {
    const std::string mode = count > 1 ? arguments[1] : "";
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (mode == "game") {
        check(loaded(folder() + L"dinput8.dll"), "Windows loads our dinput8.dll from the program folder");
        check_offline();
        check(!loaded(system_dinput()), "the system dinput8.dll waits for the first call");
        check(keyboard_works(DirectInput8Create), "the keyboard works through our dinput8.dll");
        check(loaded(system_dinput()), "DirectInput comes from the system dinput8.dll");
        check(!loaded(folder() + L"ds2s_memfix.dll"), "memfix is not loaded even if its file is present");
        check_refusal();
    } else if (mode == "control") {
        check(!loaded(folder() + L"dinput8.dll"), "control: no DLL of ours");
        check_online("control: ");
        check(keyboard_works(DirectInput8Create), "control: the keyboard works");
        Sleep(200);
        check(!refusals, "control: no message");
    } else if (mode == "chain") {
        check_online("before the chain DLL: ");
        const HMODULE chain = LoadLibraryW((folder() + L"BuildSwapLoader.dll").c_str());
        check(chain != nullptr, "the chain DLL loads");
        check_offline();
        check(loaded(folder() + L"ds2s_memfix.dll"), "an existing memfix is loaded in the same call");
        const auto create = chain ? reinterpret_cast<decltype(&DirectInput8Create)>(reinterpret_cast<void*>(
            GetProcAddress(chain, "DirectInput8Create"))) : nullptr;
        check(create && keyboard_works(create), "the keyboard works through the chain DLL");
        check_refusal();
    } else {
        std::puts("usage: autostart_test.exe game|control|chain");
        return 2;
    }
    std::printf("failures=%d\n", failures);
    return failures;
}
