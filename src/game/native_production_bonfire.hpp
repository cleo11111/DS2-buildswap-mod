#pragma once
#include "native_menu.hpp"
#include <cstdint>

namespace ds2build::native {
// The production bonfire uses FexCommandSelectJobBuilder, not the cached
// FeGroupTestBonfireTop action vector. Only this source-bound builder scope
// is eligible for adding the mod's original-menu entry.
class ProductionBonfire {
public:
    static constexpr std::uint32_t Build = 0xd6dc0;
    static constexpr std::uint32_t Finish = 0x2b670;
    using BuildFunction = NativeJobReference* (*)(void* source,
        NativeJobReference* out, std::int32_t bonfire_id);
    using FinishFunction = NativeJobReference* (*)(void* builder,
        NativeJobReference* out);
    using AppendFunction = Result (*)(void* builder, const wchar_t* caption,
        BonfireEntryHandler handler, std::uintptr_t context, void* user_data,
        std::uint32_t engine_thread);

    ProductionBonfire(std::uintptr_t game_base, AppendFunction append)
        : base_(game_base), append_(append) {}
    // Root's D6DC0 detour calls enter_source before the original, then
    // leave_source afterward, including exception paths. This invokes no
    // native code and changes no character state.
    bool enter_source(std::uintptr_t source, std::int32_t bonfire_id,
        BonfireEntryHandler handler, void* user_data,
        std::uint32_t verified_engine_thread);
    void leave_source();
    // Called only by root's 2B670 detour, before the original finalizer.
    // Native add owns the new row and its callback exactly like original rows.
    Result before_finish(void* builder);
    bool scoped() const;
    std::uintptr_t origin_operator() const;
    // Localized caption of the added bonfire entry; must stay valid for the
    // module's lifetime (the native row borrows the pointer).
    void set_entry_caption(const wchar_t* caption) { if (caption && *caption) entry_caption_ = caption; }
private:
    std::uintptr_t base_ = 0;
    AppendFunction append_ = nullptr;
    const wchar_t* entry_caption_ = L"Наборы экипировки";
};
} // namespace ds2build::native
