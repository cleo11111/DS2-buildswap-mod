#pragma once
#include "../core/build_system.hpp"
#include <array>
#include <cstddef>
#include <cstdint>

namespace ds2build::native {

// A native FeJob reference owns one reference, just like the return value of
// BonfireTop::BurnItem (RVA D2510). A handler may leave it empty for no transition.
struct NativeJobReference { std::uintptr_t pointer = 0; };
using BonfireEntryHandler = NativeJobReference* (*)(
    std::uintptr_t bonfire_top, NativeJobReference* out, void* user_data);

struct NativeComponentPath {
    std::array<std::uint32_t, 8> ids{};
    std::size_t count = 0;
};
struct BonfireEntry {
    // These must resolve to distinct existing native components. The caller
    // verifies them through the native component lookup before enabling append.
    NativeComponentPath button_path;
    NativeComponentPath description_path;
    std::uint32_t caption_id = 0x7f000001;
    std::uint32_t description_id = 0x7f000002;
    BonfireEntryHandler handler = nullptr;
    void* user_data = nullptr;
};

class NativeBonfireMenu {
public:
    explicit NativeBonfireMenu(std::uintptr_t game_base) : base_(game_base) {}
    static constexpr std::uint32_t Builder = 0xd1900;
    static constexpr std::size_t BuilderVtableIndex = 41;
    // Native builder ABI: void* (BonfireTop*, NativeActionVector* out).
    using BuilderFunction = void* (*)(void* bonfire_top, void* vector_out);

    // Called on the verified engine thread after the original builder returns.
    // This changes its temporary UI vector only, never character/save state.
    // No hook, allocation or callback is installed merely by constructing this.
    Result append(std::uintptr_t bonfire_top, void* native_vector_out,
                  const BonfireEntry& entry, bool widgets_verified,
                  std::uint32_t verified_engine_thread);

    // The FMG GetMessage hook can return these stable pointers for our new IDs.
    // All existing category/ID lookups should pass through to the original.
    static const wchar_t* text(std::int32_t category, std::int32_t id);
private:
    std::uintptr_t base_ = 0;
};
} // namespace ds2build::native
