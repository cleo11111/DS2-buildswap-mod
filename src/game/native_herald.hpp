#pragma once
#include "../core/build_system.hpp"
#include "native_components.hpp"
#include <cstdint>
#include <array>
#include <string>

namespace ds2build::native {
class NativeAdapter;

// Edits only the native level-up screen's draft model. Character changes are
// exclusively Engine transactions from the intercepted native confirm action.
class NativeHeraldDraft {
public:
    NativeHeraldDraft(std::uintptr_t game_base, NativeAdapter& adapter)
        : base_(game_base), adapter_(adapter) {}
    Result seed(std::uintptr_t group, const State&, std::size_t preset,
                const GameSnapshot& current, bool active_only = false,
                bool require_actor_stats = true, bool allow_purchases = false);
    Result refresh_purchase(const GameSnapshot& current);
    Result render_balances(const GameSnapshot& current);
    Result prepare_mouse_regions();
    bool mouse_regions_ready() const { return mouse_regions_ready_; }
    Result prepare_increase(std::int32_t native_stat, const GameSnapshot& current);
    Result quote_increase(std::int32_t native_stat, const GameSnapshot&, AllocationQuote&) const;
    Result purchase_quote(const GameSnapshot& current, AllocationQuote&) const;
    Result confirmed_quote(const GameSnapshot& current, AllocationQuote&) const;
    Result check_confirmation_close() const;
    Result finish_confirmation();
    bool changed(const AllocationQuote& quote) const { return quote.new_levels!=0 ||
        (preset_<PresetCount && quote.allocation!=ledger_.presets[preset_].allocated); }
    Result allocation(const State&, const GameSnapshot& current, Stats&) const;
    bool owns(std::uintptr_t group) const;
    bool active() const;
    void close();
    std::size_t preset() const { return preset_; }
    std::uintptr_t group() const { return group_; }
    static constexpr std::uint32_t Confirm = 0xC9F50;
    static constexpr std::uint32_t CloseGroup = 0x105B00;
    static constexpr std::uint32_t ResetInput = 0x109AF0;
    static constexpr std::uint32_t ConfirmCloseTail = 0xCA0D1;
    static constexpr std::uint32_t RestoreControls = 0x106190;
    static constexpr std::uint32_t UpdateControls = 0x106BB0;
    static constexpr std::uint32_t FrameAnimationStart = 0xB6A4F0;
    static constexpr std::uint32_t FrameAnimationEnd = 0xB6A490;
    static constexpr std::uint32_t FramePlayAnimation = 0xB6A980;
    static constexpr std::uint32_t FrameSetHidden = 0xB6A960;
private:
    bool valid_group(std::uintptr_t) const;
    std::uintptr_t base_ = 0, group_ = 0, scene_ = 0;
    NativeAdapter& adapter_;
    std::string character_id_;
    std::size_t preset_ = 0;
    std::uint32_t pool_ = 0;
    std::array<std::uint8_t,0x104> original_model_{};
    std::uint8_t original_mode_ = 0;
    bool original_captured_ = false;
    bool active_only_ = false;
    bool purchases_ = false;
    State ledger_{};
    AllocationQuote displayed_quote_{};
    bool price_displayed_ = false;
    // FE text setters borrow caption storage; retain this pool for the whole
    // module lifetime, including after a draft or its native group closes.
    nativeui::Components captions_;
    bool captions_bound_ = false;
    bool mouse_regions_ready_ = false;
    Result read_allocation(Stats&) const;
    Result render_level_colour(std::uintptr_t scene, std::int64_t current, std::int64_t preview);
    GameSnapshot original_character_{};
};

} // namespace ds2build::native
