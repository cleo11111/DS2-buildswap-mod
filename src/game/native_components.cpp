#include "native_components.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <array>
#include <cstring>

namespace ds2build::nativeui {
namespace {
constexpr std::uintptr_t ImageSize = 30892032u;
constexpr std::uintptr_t SceneVtable = 0x11D6420;
constexpr std::uintptr_t ResourceVtable = 0x11D6408;
constexpr std::uintptr_t TextVtable = 0x11DE698;

bool copy(std::uintptr_t source, void* destination, std::size_t count) {
    SIZE_T copied = 0;
    return source && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(source),
                                       destination, count, &copied) && copied == count;
}
template<class T> bool read(std::uintptr_t source, T& value) {
    return copy(source, &value, sizeof value);
}
Result failure(const char* detail) { return Result::failure(Error::AdapterFailure, detail); }
} // namespace

Result Components::bind(std::uintptr_t game_base, std::uint32_t engine_thread_id) {
    base_ = 0;
    thread_ = 0;
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (!game_base || !engine_thread_id || !read(game_base, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew <= 0 || dos.e_lfanew > 0x1000 ||
        !read(game_base + static_cast<std::uintptr_t>(dos.e_lfanew), nt) ||
        nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt.FileHeader.TimeDateStamp != 1663233821u || nt.OptionalHeader.SizeOfImage != ImageSize)
        return Result::failure(Error::VersionMismatch, "Native FE executable profile or engine thread is unavailable");
    base_ = game_base;
    thread_ = engine_thread_id;
    return Result::success();
}

Result Components::access() const {
    if (!base_ || !thread_) return failure("Native FE components are not bound to the verified profile");
    if (GetCurrentThreadId() != thread_) return failure("Native FE calls require the observed game thread");
    return Result::success();
}

Result Components::find(std::uintptr_t native_scene, std::initializer_list<std::uint32_t> path,
                        std::uintptr_t& component) const {
    component = 0;
    auto result = access();
    if (!result) return result;
    std::uintptr_t vtable = 0, resource = 0, resource_vtable = 0, root = 0;
    if (!read(native_scene, vtable) || vtable != base_ + SceneVtable ||
        !read(native_scene + 0x28, resource) || !resource ||
        !read(resource, resource_vtable) || resource_vtable != base_ + ResourceVtable ||
        !read(resource + 0x30, root) || !root)
        return failure("Native FE lookup requires the loaded graphics scene resource");
    if (path.size() == 0 || path.size() > 10) return failure("Native FE component path has an invalid length");
    std::array<std::uint32_t, 10> ids{};
    std::size_t count = 0;
    for (auto id : path) {
        if (!id) return failure("Native FE component path contains an empty ID");
        ids[count++] = id;
    }
    using Find = void* (*)(void*, std::uint32_t, std::uint32_t, std::uint32_t,
                          std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t,
                          std::uint32_t, std::uint32_t, std::uint32_t);
    const auto find = reinterpret_cast<Find>(base_ + 0xAFDA00);
    component = reinterpret_cast<std::uintptr_t>(find(reinterpret_cast<void*>(native_scene),
        ids[0], ids[1], ids[2], ids[3], ids[4], ids[5], ids[6], ids[7], ids[8], ids[9]));
    if (!component) return failure("Native FE component path was not found");
    if (!read(component, vtable) || vtable < base_ || vtable >= base_ + ImageSize) {
        component = 0;
        return failure("Native FE component lookup returned an invalid object");
    }
    return Result::success();
}

Result Components::set_text(std::uintptr_t text_component, const std::wstring& caption) {
    auto result = access();
    if (!result) return result;
    std::uintptr_t vtable = 0, style = 0;
    if (!read(text_component, vtable) || vtable != base_ + TextVtable ||
        !read(text_component + 0x38, style) || !style)
        return failure("Native FE caption target is not a loaded text field");
    if (caption.size() > 4096 || caption.find(L'\0') != std::wstring::npos)
        return failure("Native FE caption exceeds its supported text limit");
    const auto stored = captions_.insert(caption).first;
    using SetText = void (*)(void*, const wchar_t*);
    const auto set = reinterpret_cast<SetText>(base_ + 0xB6DAD0);
    set(reinterpret_cast<void*>(text_component), stored->c_str());
    std::uintptr_t applied = 0;
    if (!read(text_component + 0x50, applied) ||
        applied != reinterpret_cast<std::uintptr_t>(stored->c_str()))
        return failure("Native FE caption setter did not retain the expected text");
    return Result::success();
}

} // namespace ds2build::nativeui
