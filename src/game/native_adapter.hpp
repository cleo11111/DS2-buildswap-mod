#pragma once
#include "../core/build_system.hpp"
#include "health_share.hpp"
#include <array>
#include <cstdint>
#include <vector>
#include <string>

namespace ds2build::native {

// Addresses are verified only for Steam build 9527516, PE timestamp 1663233821.
// The loader must also verify SHA256 before it loads the module.
struct Profile {
    static constexpr std::uint32_t GameManager = 0x16148f0;
    static constexpr std::uint32_t Equip = 0x1b3d50;
    static constexpr std::uint32_t Unequip = 0x1b4330;
    static constexpr std::uint32_t RefreshSpellCapacity = 0x1b40f0;
    static constexpr std::uint32_t BonfireVtable = 0x10ba4b8;
    static constexpr std::uint32_t LevelUpVtable = 0x10b9d78;
    static constexpr std::uint32_t NativeLevelUpApply = 0x38b1a0;
    static constexpr std::uint32_t OpenLevelUp = 0x1992c0;
    static constexpr std::uint32_t SaveRequest = 0x2e7410;
    static constexpr std::uint32_t SaveTick = 0x2e6b00;
    static constexpr std::uint32_t IngameMenuState = 0x99c20;
    static constexpr std::array<std::size_t, EquipmentCount> SlotMap{
        1, 3, 5, 0, 2, 4, 6, 7, 8, 9, 10, 11, 12, 13,
        14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27};
    static constexpr std::array<std::int32_t, EquipmentCount> FeSlotMap{
        0, 2, 4, 1, 3, 5, 6, 7, 8, 9, 16, 17, 18, 19,
        12, 13, 14, 15, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29};
};

enum class Kind { Weapon, Head, Body, Arms, Legs, Ring, Ammo, Consumable, Other };
struct InventoryItem {
    ItemIdentity identity{};
    Kind kind = Kind::Other;
    std::string name;
};

struct Capabilities {
    bool exact_profile = false;
    bool inventory = false;
    bool equipment = false;
    bool statistics = false;
    bool menu_context = false;
    std::string reason;
};

// Native equip/stat operations must run on the same game thread which called
// the observed GUI step/local-player update, never from DllMain or Present.
class NativeAdapter final : public GameAdapter {
public:
    explicit NativeAdapter(std::uintptr_t game_base, SwapMode = SwapMode::FullBuild);
    Result verify_profile();
    Capabilities capabilities() const;
    Result read(GameSnapshot&, ds2build::Context&) const override;
    Result level_cost(std::uint32_t shared_soul_level,
                      std::uint64_t& cost) const override;
    bool has_item(const ItemIdentity&, std::size_t slot) const override;
    bool has_spell(const ItemIdentity&) const override;
    Result apply(const GameSnapshot& before, const GameSnapshot& after,
                 std::uint64_t transaction_id) override;
    Result rollback(const GameSnapshot& before, const GameSnapshot& after,
                    std::uint64_t transaction_id) override;
    bool requires_save_confirmation() const override { return true; }
    Result begin_native_save(std::uint64_t transaction_id,
                             const GameSnapshot& expected) override;
    Result poll_native_save(std::uint64_t& transaction_id,
                            GameSnapshot& saved, bool& completed);
    bool equipment_swap_ready() const;
    // RAM only, engine thread: puts the shared pricing level back after DS2
    // rebuilt SL from unchanged attributes. Refuses unless `current` is the exact
    // live image and its SL is exactly the derived one. Touches PlayerParam+D0,
    // the same field statistics_apply sets last; DS2 derives SL again on load.
    Result reassert_shared_level(const GameSnapshot& current, std::uint32_t level);
    bool equipment_switch_context() const;
    // [[PlayerCtrl+0xB8]+0x8] (player_action.hpp), or -1 when unreadable.
    std::int32_t action_state() const;
    Result class_base(ClassBase&) const;
    std::vector<InventoryItem> inventory() const;
    // Performs native calculation into local buffers only; never changes the
    // loaded character, souls, equipment or save. Must run on the game thread.
    Result verify_statistics_dry_run(std::string& report);
    // Explicit runtime gate after native model/UI verification. It is never
    // enabled merely by loading the DLL or running local-buffer calculations.
    Result enable_statistics_transactions();

    // Cached legacy groups are useful for diagnostics, but do not establish
    // menu context. Production context follows EventWindowManager and the
    // frontend's currently owned operator, as the game's predicates do.
    void observe_bonfire(std::uintptr_t group);
    void observe_level_up(std::uintptr_t group);
    void forget_group(std::uintptr_t group);
    void observe_engine_thread();
    bool on_engine_thread() const;
    bool bonfire_menu_active() const;
    bool level_up_menu_active() const;
    std::uintptr_t bonfire_group() const;
    std::uintptr_t level_up_group() const;
    // Capture the normal level-up screen's native origin before a custom
    // draft sets the UI model to respec mode. An original Soul Vessel screen
    // cannot acquire this claim.
    Result claim_herald_draft(std::uintptr_t group);
    void clear_herald_draft(std::uintptr_t group);
    Result discover_menu_groups();

private:
    std::uintptr_t player() const;
    std::uintptr_t equipment_inventory() const;
    ItemIdentity identity(std::uintptr_t entry) const;
    ItemIdentity spell_identity(std::uintptr_t entry) const;
    std::uintptr_t find_spell(const ItemIdentity&) const;
    std::uintptr_t find_item(const ItemIdentity&) const;
    std::uintptr_t bonfire_operator() const;
    std::uintptr_t level_up_operator() const;
    std::uintptr_t current_group(std::uintptr_t scene,
                                 std::uint32_t stack_vtable,
                                 std::uint32_t group_vtable) const;
    Result equipment_apply(const Equipment&);
    Result spells_apply(const SpellLoadout&);
    Result inventory_contents(std::vector<std::uint64_t>&) const;
    bool matches_pending_save(const GameSnapshot&) const;
    std::string pending_save_difference(const GameSnapshot&) const;
    Result statistics_apply(const GameSnapshot& current,
                            const GameSnapshot& target, bool receipt_refund);
    struct Resources {
        std::uintptr_t actor = 0;
        std::int32_t hp = 0;
        HealthShare health;   // what a forward switch keeps (health_share.hpp)
        float stamina = 0;
        struct SpellUses { ItemIdentity scroll; std::uint8_t remaining = 0; };
        std::vector<SpellUses> spells;
    };
    Result capture_resources(Resources&) const;
    Result restore_resources(const Resources&, bool owned_rollback = false) const;
    std::uintptr_t base_ = 0;
    const SwapMode mode_;
    std::uintptr_t bonfire_group_ = 0;
    std::uintptr_t level_up_group_ = 0;
    std::uintptr_t claimed_herald_group_ = 0;
    std::uintptr_t claimed_herald_operator_ = 0;
    std::uintptr_t claimed_herald_scene_ = 0;
    std::string claimed_herald_character_;
    std::uint32_t engine_thread_id_ = 0;
    bool profile_verified_ = false;
    bool statistics_calculation_verified_ = false;
    bool statistics_transactions_enabled_ = false;
    std::uint64_t save_transaction_ = 0;
    GameSnapshot save_expected_{};
    std::uintptr_t save_system_ = 0;
    std::uintptr_t save_baseline_manager_ = 0;
    std::uint32_t save_baseline_id_ = 0;
    std::uintptr_t save_session_manager_ = 0;
    std::uint32_t save_session_id_ = 0;
    std::uintptr_t save_result_ = 0;
    std::uint32_t save_baseline_error_ = 0;
    bool save_requested_ = false;
    bool save_started_ = false;
    bool save_failed_ = false;
    bool save_owns_souls_ = true;  // purchases: souls must match exactly
    std::uint64_t resource_transaction_ = 0;
    Resources transaction_resources_{};
    mutable HealthShareMemory health_memory_;
    std::uint64_t mutation_transaction_ = 0;
    GameSnapshot mutation_before_{};
    GameSnapshot mutation_after_{};
    std::vector<std::uint64_t> mutation_inventory_;
};
} // namespace ds2build::native
