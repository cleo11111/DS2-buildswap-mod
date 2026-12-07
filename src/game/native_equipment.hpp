#pragma once
#include "native_adapter.hpp"
#include <cstdint>

namespace ds2build::native { class NativeEquipmentScene; }

namespace ds2build::nativeui {

// Original FE equipment values returned by 0x35600 and consumed by 0x94330.
// This structure refers to an existing inventory index, never an item factory.
#pragma pack(push, 1)
struct FeItemData {
    std::uint8_t source = 1;
    std::uint8_t reserved = 0;
    std::uint16_t inventory_index = 0xffff;
    std::uint16_t type = 0;
};
#pragma pack(pop)
static_assert(sizeof(FeItemData) == 6, "Native FE item reference has six bytes");

struct EquipmentInterception {
    bool handled = false;
    bool accepted = false;
    Result result{};
};

// Owns only an equipment draft (gear, four ammo slots, ten quick items).
// It does not call equip/unequip, write inventory
// flags, change the actor, debit souls, save profiles or install native hooks.
// Runtime integration must prove the observed active controller and picker
// ownership before attaching them. A cached object or RTTI name is insufficient.
class EquipmentDraft {
public:
    static constexpr std::uint32_t EquipCallback = 0x94330;
    // Input confirmation precedes the vanilla actor-can-equip job factory.
    static constexpr std::uint32_t PickerConfirm = 0x94a40;
    static constexpr std::uint32_t PickerSelection = 0xbaa40;
    static constexpr std::uint32_t CloseGroup = 0x105b00;
    // bool(ignored_this, FE_slot); called at 0x96DA3 before 1AC510(nullptr).
    static constexpr std::uint32_t ClearCallback = 0x34b00;
    // Top virtual+90 precedes the vanilla actor-can-remove job factory.
    static constexpr std::uint32_t RemoveSelected = 0x94d90;
    // Context-menu availability callback, registered with the exact Top.
    static constexpr std::uint32_t CanRemoveSelected = 0x8dde0;
    static constexpr std::uint32_t ItemFeeder = 0x35600;
    static constexpr std::uint32_t EquipTopVtable = 0x10b48e8;
    static constexpr std::uint32_t ItemPickerVtable = 0x10b46c8;
    // Exact native group ABIs. The float is the second Windows x64 argument
    // (XMM1), and the input frame is a pointer to seven uint32_t values.
    using GroupStep = void (*)(void*, float, std::uint8_t, void*);
    using GroupInput = void (*)(void*);
    using EquipItem = bool (*)(void*, std::int32_t, const FeItemData*);
    using ClearItem = bool (*)(void*, std::int32_t);
    using EquippedItem = FeItemData* (*)(void*, FeItemData*, std::int32_t);
    using RefreshSlots = bool (*)(void*);
    using RefreshDescription = void (*)(void*);
    using ConfirmPicker = void (*)(void*);
    using RemoveItem = void (*)(void*);
    using CanRemoveItem = bool (*)(void*);
    static constexpr std::uint32_t TopStep = 0x97990;
    static constexpr std::uint32_t SharedGroupUpdate = 0x1093b0;
    static constexpr std::uint32_t PickerInput = 0x97090;
    static constexpr std::uint32_t SelectedDescription = 0x967e0;
    static constexpr std::uint32_t SlotRefresh = 0x97150;

    Result bind(std::uintptr_t base, std::uint32_t engine_thread_id,
                native::NativeAdapter& adapter,
                const native::NativeEquipmentScene* provider = nullptr);
    // Requires a native bonfire context and the matching loaded character.
    Result begin(const std::string& character_id, std::size_t preset,
                 const Equipment& initial);
    Result attach_top(std::uintptr_t observed_active_top,
                      std::uintptr_t observed_parent_stack,
                      std::uintptr_t observed_execution_job = 0);
    Result attach_picker(std::uintptr_t observed_active_picker);
    void forget_group(std::uintptr_t group);
    void close();
    Result select(std::size_t preset, const Equipment& initial);

    // Runtime wraps only the verified EquipTop projection/update with this
    // scope. The global feeder must pass through in every unrelated menu.
    Result enter_projection(std::uintptr_t observed_active_top);
    // Only after the provider proves an owned failed picker job and an idle
    // native stack. The original activation rebuilds graphics inside this
    // scope, so it cannot require the absent pre-activation layout.
    Result enter_recovery_projection(std::uintptr_t observed_active_top);
    // Item-picker validation (e.g. a ring already selected in another slot)
    // also reads the equipped-item feeder and must see the same draft.
    Result enter_picker_projection(std::uintptr_t observed_active_picker);
    void leave_projection();
    EquipmentInterception project(std::int32_t fe_slot, FeItemData* output);
    EquipmentInterception intercept_equip(std::int32_t fe_slot,
                                          const FeItemData* selected);
    Result read_picker_selection(std::uintptr_t picker, std::int32_t& slot,
                                 FeItemData& selected);
    // Invoke from a later game-thread tick, outside all input/projection
    // frames: native closure releases the embedded grid's graphics.
    Result close_confirmed_picker(std::uintptr_t picker);
    // Intercepts the upstream ClearCallback while the verified draft Top owns
    // the active native menu. No actual equipment removal is invoked here.
    EquipmentInterception clear(std::int32_t fe_slot);
    EquipmentInterception can_clear_selected(std::uintptr_t observed_active_top) const;
    EquipmentInterception clear_selected(std::uintptr_t observed_active_top);

    const Equipment& equipment() const { return equipment_; }
    std::size_t preset() const { return preset_; }
    bool active() const { return active_; }
    bool owns_top(std::uintptr_t group) const { return active_ && top_ && top_ == group; }
    bool owns_picker(std::uintptr_t group) const { return active_ && picker_ && picker_ == group; }
    bool dirty() const { return equipment_ != initial_; }
    std::uint64_t generation() const { return generation_; }
    // Call only after Engine::save_preset accepted the explicit save action.
    void acknowledge_saved();

    // Canonical core slot or EquipmentCount for unsupported FE values.
    static std::size_t core_slot(std::int32_t fe_slot);

private:
    Result access() const;
    Result check_character() const;
    Result check_top() const;
    Result check_top_structure(bool require_graphics = true) const;
    Result check_resource_owner(std::uintptr_t top, std::uintptr_t warehouse,
                                bool require_graphics = true) const;
    Result check_picker() const;
    Result check_picker_idle() const;
    Result validate_equipment(const Equipment&) const;
    Result selected_top_slot(std::uintptr_t observed_active_top, std::int32_t& fe_slot) const;
    EquipmentInterception assign(std::int32_t fe_slot, const ItemIdentity&);
    std::uintptr_t base_ = 0;
    std::uint32_t thread_ = 0;
    native::NativeAdapter* adapter_ = nullptr;
    // Optional lifetime owner for a separately allocated original native UI.
    // It must outlive this draft and prove live native job/stack ownership.
    const native::NativeEquipmentScene* provider_ = nullptr;
    std::uintptr_t top_ = 0, picker_ = 0, warehouse_ = 0;
    std::uintptr_t parent_stack_ = 0, parent_stack_vtable_ = 0;
    std::uintptr_t execution_job_ = 0;
    std::uint32_t projection_depth_ = 0;
    std::string character_id_;
    Equipment actual_at_open_{}, initial_{}, equipment_{};
    std::size_t preset_ = 0;
    std::uint64_t generation_ = 0;
    bool active_ = false;
};

} // namespace ds2build::nativeui
