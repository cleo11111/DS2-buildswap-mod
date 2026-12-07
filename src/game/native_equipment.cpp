#include "native_equipment.hpp"
#include "native_equipment_scene.hpp"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <array>
#include <cstring>
#include <utility>

namespace ds2build::nativeui {
namespace {
constexpr auto FeSlots = native::Profile::FeSlotMap;
constexpr std::uintptr_t ImageSize = 30892032;
bool copy(std::uintptr_t source, void* output, std::size_t length) {
    SIZE_T copied = 0;
    return source && output && ReadProcessMemory(GetCurrentProcess(),
        reinterpret_cast<const void*>(source), output, length, &copied) && copied == length;
}
template<class T> bool read(std::uintptr_t source, T& output) {
    return copy(source, &output, sizeof output);
}
Result failure(const char* detail) { return Result::failure(Error::AdapterFailure, detail); }
EquipmentInterception rejected(Result result) { return {true, false, std::move(result)}; }
bool member(std::uintptr_t stack, std::uintptr_t group) {
    // 1BAF0 -> 23E90 uses 64-bit [stack+68] and eight inline qword pointers.
    std::uint64_t count = 0;
    if (!stack || !group || !read(stack + 0x68, count) || !count || count > 8)
        return false;
    std::array<std::uintptr_t, 8> groups{};
    if (!copy(stack + 0x20, groups.data(), static_cast<std::size_t>(count) * sizeof(groups[0])))
        return false;
    for (std::size_t i = 0; i < count; ++i) if (groups[i] == group) return true;
    return false;
}
} // namespace

std::size_t EquipmentDraft::core_slot(std::int32_t fe_slot) {
    for (std::size_t i = 0; i < FeSlots.size(); ++i)
        if (FeSlots[i] == fe_slot) return i;
    return EquipmentCount;
}

Result EquipmentDraft::bind(std::uintptr_t base, std::uint32_t engine_thread_id,
                            native::NativeAdapter& adapter,
                            const native::NativeEquipmentScene* provider) {
    close();
    base_ = 0; thread_ = 0; adapter_ = nullptr; provider_ = nullptr;
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (!base || !engine_thread_id || !adapter.capabilities().exact_profile ||
        !read(base, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew <= 0 || dos.e_lfanew > 0x1000 ||
        !read(base + static_cast<std::uintptr_t>(dos.e_lfanew), nt) ||
        nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt.FileHeader.TimeDateStamp != 1663233821u || nt.OptionalHeader.SizeOfImage != ImageSize)
        return Result::failure(Error::VersionMismatch, "Equipment draft requires the verified SotFS profile");
    constexpr std::array<std::uint8_t,15> SelectionPrefix{
        0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xec,0x20};
    constexpr std::array<std::uint8_t,15> ClosePrefix{
        0x40,0x53,0x48,0x83,0xec,0x20,0x48,0x8b,0x01,0x48,0x8b,0xd9,0xff,0x50,0x30};
    std::array<std::uint8_t,15> selection{},close_bytes{};
    if(!copy(base+PickerSelection,selection.data(),selection.size()) || selection!=SelectionPrefix ||
       !copy(base+CloseGroup,close_bytes.data(),close_bytes.size()) || close_bytes!=ClosePrefix)
        return Result::failure(Error::VersionMismatch,"Native picker selection/closure profile differs");
    base_ = base; thread_ = engine_thread_id; adapter_ = &adapter; provider_ = provider;
    return Result::success();
}

Result EquipmentDraft::access() const {
    if (!base_ || !thread_ || !adapter_) return failure("Equipment draft is not bound");
    if (GetCurrentThreadId() != thread_ || !adapter_->on_engine_thread())
        return failure("Equipment draft requires the observed game thread");
    return Result::success();
}

Result EquipmentDraft::validate_equipment(const Equipment& equipment) const {
    for (std::size_t i = 0; i < EquipmentCount; ++i) {
        if (!adapter_->has_item(equipment[i], i))
            return Result::failure(Error::MissingItem, "Draft item is missing or incompatible with this slot");
        if (!equipment[i].empty())
            for (std::size_t j = 0; j < i; ++j)
                if (equipment[i] == equipment[j])
                    return Result::failure(Error::InvalidItem, "An inventory instance occurs twice in the equipment draft");
    }
    return Result::success();
}

Result EquipmentDraft::begin(const std::string& character_id, std::size_t preset,
                             const Equipment& initial) {
    auto result = access(); if (!result) return result;
    if (active_) return failure("An equipment draft session is already open");
    if (preset >= PresetCount) return Result::failure(Error::InvalidIndex, "Invalid equipment preset page");
    GameSnapshot snapshot{}; Context context{};
    result = adapter_->read(snapshot, context); if (!result) return result;
    if (snapshot.character_id != character_id)
        return Result::failure(Error::WrongCharacter, "Equipment draft belongs to another character");
    if (!context.at_bonfire || !context.alive)
        return Result::failure(Error::NotAtBonfire, "Equipment drafts can be opened only at a bonfire");
    result = validate_equipment(initial); if (!result) return result;
    character_id_ = character_id; preset_ = preset;
    initial_ = initial; equipment_ = initial; actual_at_open_ = snapshot.equipment;
    top_ = picker_ = warehouse_ = parent_stack_ = parent_stack_vtable_ = execution_job_ = 0;
    projection_depth_ = 0;
    ++generation_; active_ = true;
    return Result::success();
}

Result EquipmentDraft::check_character() const {
    auto result = access(); if (!result) return result;
    if (!active_) return failure("Equipment draft session is closed");
    GameSnapshot snapshot{}; Context context{};
    result = adapter_->read(snapshot, context); if (!result) return result;
    if (snapshot.character_id != character_id_)
        return Result::failure(Error::WrongCharacter, "The character changed while editing an equipment draft");
    if (!context.alive) return Result::failure(Error::UnsafeSwitch, "Equipment draft character is no longer alive");
    if (snapshot.equipment != actual_at_open_)
        return Result::failure(Error::ExternalProgression, "Actual equipment changed while editing the draft");
    return Result::success();
}

Result EquipmentDraft::check_top() const {
    auto result = check_character(); if (!result) return result;
    return check_top_structure();
}

Result EquipmentDraft::check_resource_owner(std::uintptr_t top, std::uintptr_t warehouse,
                                           bool require_graphics) const {
    // A registered provider proves its own allocation's lifetime, originating
    // bonfire and active execution job. Otherwise only the original production
    // frontend route may own this resource; a cached warehouse is insufficient.
    std::uintptr_t native_operator = 0;
    if (provider_) {
        if (!provider_->owns_top(top) || !(native_operator = provider_->operator_owner()))
            return failure("The native equipment provider no longer owns this active controller");
    } else {
        std::uintptr_t gm = 0, frontend = 0;
        if (!read(base_ + 0x16148f0, gm) || !read(gm + 0x22e0, frontend) ||
            !read(frontend + 0xf8, native_operator) || !native_operator)
            return failure("The native frontend no longer owns the equipment operator");
    }
    std::uintptr_t operator_vtable = 0, warehouse_owner = 0;
    std::uintptr_t scene = 0, scene_vtable = 0, scene_warehouse = 0;
    std::uintptr_t warehouse_vtable = 0, graphics = 0, graphics_vtable = 0;
    if (!warehouse || warehouse + 0xf8 != top ||
        !read(native_operator, operator_vtable) || operator_vtable != base_ + 0x10b3df8 ||
        native_operator + 0xd38 != warehouse ||
        !read(warehouse + 0xa290, warehouse_owner) || warehouse_owner != native_operator ||
        !read(native_operator + 0xd8, scene) ||
        !read(scene, scene_vtable) || scene_vtable != base_ + 0x10b5de8 ||
        !read(scene + 0x98, scene_warehouse) || scene_warehouse != warehouse ||
        !read(warehouse, warehouse_vtable) || warehouse_vtable != base_ + 0x10b5da0 ||
        (require_graphics && (!read(top + 8, graphics) ||
         !read(graphics, graphics_vtable) || graphics_vtable != base_ + 0x11d6420)))
        return failure("Observed equipment controller has no matching loaded native owner resource");
    return Result::success();
}

Result EquipmentDraft::check_top_structure(bool require_graphics) const {
    std::uintptr_t vtable = 0, self = 0, warehouse = 0, component_warehouse = 0;
    std::uintptr_t component_vtable = 0;
    std::uint8_t active = 0;
    if (!top_ || !read(top_, vtable) || vtable != base_ + EquipTopVtable ||
        !read(top_ + 0x70, self) || self != top_ ||
        !read(top_ + 0x1e, active) || active != 1 ||
        !read(top_ + 0xd0, warehouse) || warehouse != warehouse_ || !warehouse ||
        !read(top_ + 0x560, component_vtable) || component_vtable != base_ + 0x10b4468 ||
        !read(top_ + 0x578, component_warehouse) || component_warehouse != warehouse)
        return failure("The observed equipment controller is no longer owned by this draft");
    std::uintptr_t owner = 0, stack_owner = 0, stack_vtable = 0;
    std::uintptr_t job = 0, job_vtable = 0, job_stack = 0, job_target = 0;
    std::uint8_t started = 0;
    // A normal TopSelect owns this FexGroupExecJob at parent_stack+8. The
    // bonfire command dialog may instead retain it inside its command job
    // chain, so retain the exact execution job captured by the opener.
    // Top+60 belongs to Top's own stack and is its item-picker job slot.
    if (!parent_stack_ || !read(parent_stack_, stack_vtable) ||
        stack_vtable != parent_stack_vtable_ ||
        !read(top_ + 0x10, owner) || (!provider_ && !owner) ||
        !read(parent_stack_ + 0x18, stack_owner) || stack_owner != owner ||
        !member(parent_stack_, top_) || !(job = execution_job_) ||
        !read(job, job_vtable) || job_vtable != base_ + 0x10b0bd0 ||
        !read(job + 0x18, job_stack) || job_stack != parent_stack_ ||
        !read(job + 0x20, job_target) || job_target != top_ ||
        !read(job + 0x28, started) || started != 1)
        return failure("The equipment controller is absent from its active native execution stack");
    return check_resource_owner(top_, warehouse_, require_graphics);
}

Result EquipmentDraft::attach_top(std::uintptr_t observed_active_top,
                                 std::uintptr_t observed_parent_stack,
                                 std::uintptr_t observed_execution_job) {
    auto result = check_character(); if (!result) return result;
    std::uintptr_t vtable = 0, self = 0, warehouse = 0, component_warehouse = 0;
    if (!read(observed_active_top, vtable) || vtable != base_ + EquipTopVtable ||
        !read(observed_active_top + 0x70, self) || self != observed_active_top ||
        !read(observed_active_top + 0xd0, warehouse) || !warehouse ||
        !read(observed_active_top + 0x578, component_warehouse) || component_warehouse != warehouse)
        return failure("Observed native EquipTop ownership does not match the verified layout");
    result = check_resource_owner(observed_active_top, warehouse); if (!result) return result;
    std::uintptr_t stack_vtable = 0, push = 0, pop = 0;
    if (!read(observed_parent_stack, stack_vtable) || stack_vtable < base_ ||
        stack_vtable >= base_ + ImageSize || !read(stack_vtable, push) ||
        !read(stack_vtable + 8, pop) || push != base_ + 0x1baf0 || pop != base_ + 0x1bae0)
        return failure("Observed equipment parent is not the verified native group stack");
    top_ = observed_active_top; warehouse_ = warehouse; picker_ = 0;
    parent_stack_ = observed_parent_stack; parent_stack_vtable_ = stack_vtable;
    execution_job_ = observed_execution_job;
    if (!execution_job_) read(parent_stack_ + 8, execution_job_);
    result = check_top_structure();
    if (!result) top_ = warehouse_ = parent_stack_ = parent_stack_vtable_ = execution_job_ = 0;
    return result;
}

Result EquipmentDraft::check_picker() const {
    auto result = check_character(); if (!result) return result;
    // 8C5B0 queues 998A0 before opening ItemEquip: Top's graphics are
    // deliberately absent throughout a live picker, while its job/stack
    // ownership remains intact. Validate that ownership without its graphics.
    result = check_top_structure(false); if (!result) return result;
    // ItemEquip has a different base layout from EquipTop. Its original stack
    // lives at +50, wrapper+1FF0 refers to that stack, and component+2028 owns
    // the warehouse (8C0D0/8C1F9); +D0 is unrelated UI state.
    std::uintptr_t vtable = 0, self = 0, owner = 0, stack_wrapper = 0;
    std::uintptr_t warehouse = 0, component_vtable = 0, parent_stack_vtable = 0;
    std::uint8_t active = 0;
    if (!picker_ || !read(picker_, vtable) || vtable != base_ + ItemPickerVtable ||
        !read(picker_ + 0x10, owner) || owner != top_ ||
        !read(picker_ + 0x1e, active) || active != 1 ||
        !read(picker_ + 0x68, self) || self != picker_ ||
        !read(top_ + 0x58, parent_stack_vtable) || parent_stack_vtable != base_ + 0x10b4a38 ||
        !member(top_ + 0x58, picker_) ||
        !read(picker_ + 0x1ff0, stack_wrapper) || stack_wrapper != picker_ + 0x50 ||
        !read(picker_ + 0x2010, component_vtable) || component_vtable != base_ + 0x10b4468 ||
        !read(picker_ + 0x2028, warehouse) || warehouse != warehouse_)
        return failure("The item picker is not owned by this equipment draft");
    // ItemEquip is a composite controller: its D0/D8 graphics hooks are
    // native no-ops, and its own +8 remains null even while the list is visible.
    // 8C3D0 embeds the item grid at+328; native activation pushes that child
    // into the picker's +50 stack. Check that live composition instead.
    const auto grid=picker_+0x328;
    std::uintptr_t grid_vtable=0,grid_owner=0,picker_stack_vtable=0;
    std::uint8_t grid_active=0;
    if(!read(picker_+0x50,picker_stack_vtable) || picker_stack_vtable!=base_+0x10b4848 ||
       !read(grid,grid_vtable) || grid_vtable!=base_+0x10b8838 ||
       !read(grid+0x10,grid_owner) || grid_owner!=picker_ ||
       !read(grid+0x1e,grid_active) || grid_active!=1 || !member(picker_+0x50,grid) ||
       (provider_ && !provider_->owns_picker(picker_)))
        return failure("The owned item picker's native grid is not active");
    return Result::success();
}

Result EquipmentDraft::attach_picker(std::uintptr_t observed_active_picker) {
    auto result = check_character(); if (!result) return result;
    result = check_top_structure(false); if (!result) return result;
    const auto previous = picker_; picker_ = observed_active_picker;
    result = check_picker();
    if (!result) picker_ = previous;
    return result;
}

void EquipmentDraft::forget_group(std::uintptr_t group) {
    if (group == top_) close();
    else if (group == picker_) picker_ = 0;
}

void EquipmentDraft::close() {
    active_ = false; top_ = picker_ = warehouse_ = 0; projection_depth_ = 0;
    parent_stack_ = parent_stack_vtable_ = execution_job_ = 0;
    character_id_.clear(); initial_ = {}; equipment_ = {}; actual_at_open_ = {};
    ++generation_;
}

Result EquipmentDraft::select(std::size_t preset, const Equipment& initial) {
    auto result = check_top(); if (!result) return result;
    if (picker_) return failure("Close the item picker before changing equipment pages");
    if (projection_depth_) return failure("Equipment page cannot change during native projection");
    if (preset >= PresetCount) return Result::failure(Error::InvalidIndex, "Invalid equipment preset page");
    result = validate_equipment(initial); if (!result) return result;
    preset_ = preset; initial_ = initial; equipment_ = initial; ++generation_;
    return Result::success();
}

Result EquipmentDraft::enter_projection(std::uintptr_t observed_active_top) {
    auto result = check_top(); if (!result) return result;
    if (observed_active_top != top_) return failure("Native projection belongs to another equipment controller");
    if (projection_depth_ >= 8) return failure("Native equipment projection nesting is invalid");
    ++projection_depth_;
    return Result::success();
}
Result EquipmentDraft::enter_recovery_projection(std::uintptr_t observed_active_top) {
    auto result = check_character(); if (!result) return result;
    result = check_top_structure(false); if (!result) return result;
    if (observed_active_top != top_ || !provider_ || !provider_->picker_recovery_ready())
        return failure("Native graphics recovery has no owned failed picker transition");
    if (projection_depth_)
        return failure("Native graphics recovery cannot run inside an equipment frame");
    ++projection_depth_;
    return Result::success();
}
Result EquipmentDraft::enter_picker_projection(std::uintptr_t observed_active_picker) {
    auto result = check_picker(); if (!result) return result;
    if (observed_active_picker != picker_) return failure("Native projection belongs to another item picker");
    if (projection_depth_ >= 8) return failure("Native item-picker projection nesting is invalid");
    ++projection_depth_;
    return Result::success();
}
void EquipmentDraft::leave_projection() { if (projection_depth_) --projection_depth_; }

EquipmentInterception EquipmentDraft::project(std::int32_t fe_slot, FeItemData* output) {
    if (!active_ || !projection_depth_) return {};
    if (!output) return rejected(failure("Native equipment projection has no output buffer"));
    *output = {};
    // The session/character snapshot was checked at scope entry on this same
    // game thread. Recheck dynamic stack ownership here; avoid repeating a
    // whole character snapshot for each of the native page's 35 feeder calls.
    auto result = access(); if (!result) return rejected(std::move(result));
    // Scope entry already checked Top graphics or the picker's active grid. A
    // picker scope must not require the deliberately freed Top layout.
    result = check_top_structure(false); if (!result) return rejected(std::move(result));
    const auto slot = core_slot(fe_slot);
    // Spell/other native slots outside the build remain empty. The build also
    // includes ten quick items and four arrow/bolt slots.
    if (slot == EquipmentCount) return {true, true, Result::success()};
    const auto& item = equipment_[slot];
    if (!adapter_->has_item(item, slot))
        return rejected(Result::failure(Error::MissingItem, "Draft item is no longer in the owned inventory"));
    if (!item.empty()) output->inventory_index = static_cast<std::uint16_t>(item.instance_id - 1);
    return {true, true, Result::success()};
}

EquipmentInterception EquipmentDraft::assign(std::int32_t fe_slot, const ItemIdentity& item) {
    const auto slot = core_slot(fe_slot);
    if (slot == EquipmentCount)
        return rejected(Result::failure(Error::InvalidItem, "This slot is outside the build's equipment slots"));
    if (!adapter_->has_item(item, slot))
        return rejected(Result::failure(Error::MissingItem, "Selected item is not owned or does not fit this equipment slot"));
    auto next = equipment_;
    // Moving an owned instance between weapon/ring slots never duplicates it.
    if (!item.empty()) for (auto& old : next) if (old == item) old = {};
    next[slot] = item;
    if (next != equipment_) { equipment_ = next; ++generation_; }
    return {true, true, Result::success()};
}

EquipmentInterception EquipmentDraft::intercept_equip(std::int32_t fe_slot,
                                                      const FeItemData* selected) {
    if (!active_) return {};
    auto result = check_picker(); if (!result) return rejected(std::move(result));
    FeItemData value{};
    if (!copy(reinterpret_cast<std::uintptr_t>(selected), &value, sizeof value) || value.type != 0)
        return rejected(Result::failure(Error::InvalidItem, "Native selection is not an owned equipment item reference"));
    if (value.inventory_index == 0xffff) return assign(fe_slot, {});
    if (value.inventory_index >= 3840)
        return rejected(Result::failure(Error::InvalidItem, "Native selected inventory index is invalid"));
    for (const auto& item : adapter_->inventory())
        if (item.identity.instance_id == std::uint64_t(value.inventory_index) + 1)
            return assign(fe_slot, item.identity);
    return rejected(Result::failure(Error::MissingItem, "Native selected item is absent from the owned inventory"));
}

Result EquipmentDraft::check_picker_idle() const {
    std::uintptr_t running=1,queued=1;
    if(!read(picker_+0x58,running) || running || !read(picker_+0x60,queued) || queued)
        return failure("The item picker already has a pending native action");
    return Result::success();
}

Result EquipmentDraft::read_picker_selection(std::uintptr_t picker,std::int32_t& slot,
                                             FeItemData& selected) {
    auto result=attach_picker(picker);if(!result)return result;
    result=check_picker_idle();if(!result)return result;
    if(!read(picker+0x2008,slot) || core_slot(slot)==EquipmentCount)
        return Result::failure(Error::InvalidItem,"The selected native slot is outside this equipment draft");
    using ReadSelection=FeItemData*(*)(void*,FeItemData*);
    selected={};
    auto* output=reinterpret_cast<ReadSelection>(base_+PickerSelection)(
        reinterpret_cast<void*>(picker+0x328),&selected);
    // BAA40 returns source0/indexFFFF for an absent row. An invalid confirm
    // must not be confused with the separate, deliberate Remove command.
    if(output!=&selected || selected.source!=1 || selected.type!=0 || selected.inventory_index>=3840)
        return Result::failure(Error::InvalidItem,"The native picker has no owned equipment row selected");
    return Result::success();
}

Result EquipmentDraft::close_confirmed_picker(std::uintptr_t picker) {
    auto result=check_picker();if(!result)return result;
    if(picker!=picker_ || projection_depth_)
        return failure("Picker closure must run after its input frame has returned");
    result=check_picker_idle();if(!result)return result;
    result=enter_picker_projection(picker);if(!result)return result;
    // Same close operation used by the native successful-confirm callback
    // 94C20. The surrounding native picker job still owns this group and will
    // pop it and restore Top in its ordinary completion sequence.
    using Close=void(*)(void*);
    reinterpret_cast<Close>(base_+CloseGroup)(reinterpret_cast<void*>(picker));
    leave_projection();
    std::uint8_t active=1;
    if(!read(picker+0x1e,active) || active)
        return failure("Native picker close did not deactivate the confirmed group");
    forget_group(picker);
    return Result::success();
}

EquipmentInterception EquipmentDraft::clear(std::int32_t fe_slot) {
    if (!active_) return {};
    auto result = check_top(); if (!result) return rejected(std::move(result));
    return assign(fe_slot, {});
}

Result EquipmentDraft::selected_top_slot(std::uintptr_t top, std::int32_t& fe_slot) const {
    fe_slot = -1;
    auto result = check_top(); if (!result) return result;
    if (top != top_ || (provider_ && !provider_->top_graphics_ready(top)))
        return failure("Remove command has no ready owned equipment controller");
    // Mirror 8EA70's bounded lookup: Top+28 is a widget ID, not an FE slot.
    // Native IDs start at22 and advance only for nonnull descriptor pointers.
    // Do not call the native resolver: an unknown widget would assert there.
    std::uint32_t selected = 0, widget = 22;
    if (!read(top_ + 0x28, selected)) return failure("Selected equipment widget is unavailable");
    for (std::size_t i = 0; i < 35; ++i) {
        std::uintptr_t descriptor = 0;
        if (!read(base_ + 0x1561ef0 + i * 8, descriptor))
            return failure("Native equipment descriptor table is unavailable");
        if (!descriptor) continue;
        if (widget++ != selected) continue;
        std::uint32_t bound_widget = 0;
        if (descriptor < base_ || descriptor > base_ + ImageSize - 0x14 ||
            !read(descriptor, fe_slot) || !read(descriptor + 0x10, bound_widget) ||
            bound_widget != selected || core_slot(fe_slot) == EquipmentCount)
            return Result::failure(Error::InvalidItem,"Selected widget is outside the build's equipment slots");
        return Result::success();
    }
    return Result::failure(Error::InvalidItem,"No native equipment slot is selected");
}

EquipmentInterception EquipmentDraft::can_clear_selected(std::uintptr_t top) const {
    if (!active_ || top != top_) return {};
    std::int32_t slot = -1;
    auto result = selected_top_slot(top, slot); if (!result) return rejected(std::move(result));
    const auto index = core_slot(slot);
    return {true, !equipment_[index].empty(), Result::success()};
}

EquipmentInterception EquipmentDraft::clear_selected(std::uintptr_t top) {
    if (!active_ || top != top_) return {};
    std::int32_t slot = -1;
    auto result = selected_top_slot(top, slot); if (!result) return rejected(std::move(result));
    // Only the draft changes. The ordinary native Top pass sees the changed
    // feeder value and refreshes icons/description in its existing order.
    return assign(slot, {});
}

void EquipmentDraft::acknowledge_saved() {
    if (active_ && GetCurrentThreadId() == thread_) initial_ = equipment_;
}

} // namespace ds2build::nativeui
