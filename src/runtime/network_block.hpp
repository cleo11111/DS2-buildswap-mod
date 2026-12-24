#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdint>
#include <cstring>

namespace ds2build::runtime {

// No program can use Windows sockets before WSAStartup succeeds. The game calls it
// once at start, so a WSAStartup that always fails keeps the whole process offline.
using WinsockStartup = int(WINAPI*)(WORD, void*);
using WinsockCleanup = int(WINAPI*)();

inline WinsockStartup winsock_startup() {
    const HMODULE winsock = GetModuleHandleW(L"ws2_32.dll");  // a static import of the game
    return winsock ? reinterpret_cast<WinsockStartup>(reinterpret_cast<void*>(
        GetProcAddress(winsock, "WSAStartup"))) : nullptr;
}

// Asks Windows itself instead of trusting a setting or a file name.
inline bool network_blocked() {
    const auto startup = winsock_startup();
    if (!startup) return false;
    alignas(16) unsigned char data[1024]{};  // WSADATA is smaller
    if (startup(MAKEWORD(2, 2), data) != 0) return true;
    if (const auto cleanup = reinterpret_cast<WinsockCleanup>(reinterpret_cast<void*>(
            GetProcAddress(GetModuleHandleW(L"ws2_32.dll"), "WSACleanup")))) cleanup();
    return false;
}

// Replaces the start of WSAStartup in this process only: mov eax, WSASYSNOTREADY; ret.
inline bool block_network() {
    auto* const code = reinterpret_cast<unsigned char*>(winsock_startup());
    if (!code) return false;
    static constexpr unsigned char refuse[6] = {0xB8, 0x6B, 0x27, 0x00, 0x00, 0xC3};
    DWORD before = 0;
    if (!VirtualProtect(code, 8, PAGE_EXECUTE_READWRITE, &before)) return false;
    if (reinterpret_cast<std::uintptr_t>(code) % 8 == 0) {  // one write: other threads never see half of it
        LONG64 value = 0;
        std::memcpy(&value, code, sizeof value);
        std::memcpy(&value, refuse, sizeof refuse);
        InterlockedExchange64(reinterpret_cast<volatile LONG64*>(code), value);
    } else {
        std::memcpy(code, refuse, sizeof refuse);
    }
    DWORD ignored = 0;
    VirtualProtect(code, 8, before, &ignored);
    FlushInstructionCache(GetCurrentProcess(), code, 8);
    return network_blocked();
}

}  // namespace ds2build::runtime
