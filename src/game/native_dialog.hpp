#pragma once
#include "native_menu.hpp"
#include <set>
#include <string>

namespace ds2build::native {

using NativeDialogHandler = NativeJobReference* (*)(void* context, NativeJobReference* out);
struct NativeDialogChoice {
    std::wstring caption;
    NativeDialogHandler handler = nullptr;
    void* context = nullptr;
};
struct NativeDialogConfig {
    std::int32_t selected = 0;
    std::int32_t visible_rows = 20;
    std::uint32_t flags = 0;
};
static_assert(sizeof(NativeDialogConfig) == 12);

// Reuses the production FexCommandSelectDialog builder, fonts, row art,
// selection controls and native FeJob ownership. No hook is installed here.
// bind requires the loader's exact EXE verification and observed engine thread.
// Runtime must prove that the supplied builder/style is owned by the active
// original FE operator, not just a cached object found by RTTI.
class NativeCommandDialog {
public:
    explicit NativeCommandDialog(std::uintptr_t base) : base_(base) {}
    Result bind(std::uint32_t engine_thread_id);
    Result append(void* native_builder, const std::wstring& caption,
                  NativeDialogHandler handler, void* context);
    Result append(void* native_builder, const std::wstring& caption,
                  BonfireEntryHandler handler, std::uintptr_t context, void* user_data);
    Result create(std::uintptr_t original_style, const NativeDialogConfig& config,
                  const std::wstring& title, const NativeDialogChoice* choices,
                  std::size_t count, NativeJobReference& out);
    // Copies style+8 and native config+8A0 from the observed production builder.
    Result create_from_builder(void* original_builder, const std::wstring& title,
                               const NativeDialogChoice* choices, std::size_t count,
                               NativeJobReference& out);
    Result release(NativeJobReference& reference) const;

private:
    Result access() const;
    Result builder_profile(std::uintptr_t builder, std::uint64_t& count) const;
    Result style_profile(std::uintptr_t style) const;
    const wchar_t* retain(const std::wstring& caption);
    Result make_entry_job(NativeDialogHandler handler, void* context,
                          NativeJobReference& out) const;
    Result append_owned_job(void* builder, const std::wstring& caption,
                            NativeJobReference& reference);
    std::uintptr_t base_ = 0;
    std::uint32_t thread_ = 0;
    // Row ctor2A8E0 and title setter2C580 borrow UTF-16 pointers. Keep this
    // object alive until every native dialog/job that uses its strings closes.
    std::set<std::wstring> captions_;
};

// Exact callback expected by ProductionBonfire::AppendFunction. Captions are
// retained by a module-lifetime native dialog instance; input job ref is consumed
// by original 2B240. This creates one native UI action and no character writes.
Result append_native_command(void* builder, const wchar_t* caption,
                             BonfireEntryHandler handler, std::uintptr_t context,
                             void* user_data, std::uint32_t engine_thread_id);

} // namespace ds2build::native
