#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <cstdio>
#include <string>

namespace ds2build::runtime {

inline constexpr const char* Version = "1.0.0";

// Every RVA of the mod was verified against this exact DarkSoulsII.exe.
inline constexpr const char* SupportedGameHash =
    "0045931b8914504531b7864a9488d396dc50cbaf524964016e1d69c3d1173131";

inline std::string hash_file(const wchar_t* path) {
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::string result;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0 &&
        BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) >= 0) {
        static unsigned char buffer[65536];
        DWORD read = 0;
        bool ok = true;
        for (;;) {
            if (!ReadFile(file, buffer, sizeof(buffer), &read, nullptr)) { ok = false; break; }
            if (!read) break;
            if (BCryptHashData(hash, buffer, read, 0) < 0) { ok = false; break; }
        }
        unsigned char digest[32];
        if (ok && BCryptFinishHash(hash, digest, sizeof(digest), 0) >= 0) {
            char hex[65]{};
            for (int n = 0; n < 32; ++n) std::snprintf(hex + n * 2, 3, "%02x", digest[n]);
            result = hex;
        }
    }
    if (hash) BCryptDestroyHash(hash);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    CloseHandle(file);
    return result;
}

// Shown only when the mod does not start: an ordinary Windows message, not a
// game overlay. Both languages, because Steam may not be ready to ask yet.
inline void show_refusal(const wchar_t* russian, const wchar_t* english) {
    const std::wstring text = std::wstring(L"Мод BuildSwap не включён. Игра продолжит работать без него.\n\n") +
        russian + L"\n\n----------\n\nBuildSwap is not running. The game continues without it.\n\n" + english;
    MessageBoxW(nullptr, text.c_str(), L"BuildSwap", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND | MB_TOPMOST);
}

}  // namespace ds2build::runtime
