#pragma once
#include "native_menu.hpp"
#include <array>
#include <cstdint>

namespace ds2build::native {

// Opens the original embedded EquipmentTop using the same FexGroupExecJob
// factory as FeGroupInGameTopSelect. The root runtime supplies a proven
// production bonfire child and handles the returned owned FeJob reference.
// This helper changes UI navigation only; it never calls equip/unequip.
class NativeEquipmentScene {
public:
    explicit NativeEquipmentScene(std::uintptr_t base) : base_(base) {}
    static constexpr std::uint32_t OpenGroupJob = 0x5b610;
    static constexpr std::uint32_t EquipmentTopVtable = 0x10b48e8;
    static constexpr std::uint32_t ItemPickerVtable = 0x10b46c8;

    Result bind(std::uint32_t engine_thread_id);
    Result prepare(std::uintptr_t bonfire_child);
    Result step_resources();
    bool resources_ready() const;
    std::uintptr_t operator_owner() const { return operator_; }
    Result open(std::uintptr_t bonfire_child, NativeJobReference& out);
    // A reserved top is exposed before native Push completes so runtime may
    // prepare its draft. Live ownership additionally requires actual native
    // stack membership, its originating job, parent and original warehouse.
    std::uintptr_t expected_top() const { return top_; }
    std::uintptr_t parent_stack() const { return origin_ ? origin_ + 0x30 : 0; }
    std::uintptr_t execution_job() const { return job_; }
    std::uintptr_t live_top() const;
    // Ownership survives the native picker job's 998A0 graphics cleanup.
    bool owns_top(std::uintptr_t group) const;
    bool top_graphics_ready(std::uintptr_t group) const;
    bool owns_picker(std::uintptr_t group) const;
    struct PickerJobSnapshot {
        std::uintptr_t job = 0, proxy = 0;
        std::int32_t refs = 0, slot = 0;
        std::uint32_t state = 0, current_child = 0;
        std::uint64_t child_count = 0;
        std::array<std::uintptr_t,3> children{};
        std::array<std::uint32_t,3> child_states{};
        std::uintptr_t picker_group = 0;
        std::uint32_t resource_kind = 0, resource_index = 0, loading_style = 0;
        std::uintptr_t handle = 0, secondary_handle = 0;
        std::uint32_t handle_state = 0, secondary_state = 0;
        std::uint64_t archive_count = 0;
        std::uintptr_t archive_entry = 0;
        bool handle_readable = false, archive_readable = false, secondary_readable = false;
    };
    // Call after the original 8E0D0 factory, while its output still owns a
    // reference. This reference observes the native transition; it never Runs
    // or changes a job. Release is explicit so failure evidence survives UI
    // recovery, and only succeeds once native execution has relinquished it.
    Result track_picker_job(std::uintptr_t job, std::uintptr_t parent_stack,
                            std::uintptr_t warehouse, std::int32_t slot);
    bool picker_job_snapshot(PickerJobSnapshot& out) const;
    bool has_tracked_picker_job() const { return picker_job_ != 0; }
    bool picker_recovery_ready() const;
    Result release_picker_job();
    bool pending() const;
    bool completed() const;
    void close();
    // UI closure and resource destruction are separate: native callers may
    // still own and tick the completed job. Poll on the observed game thread.
    Result retire();
    bool retiring() const { return retiring_; }

private:
    Result access() const;
    bool origin_current() const;
    bool warehouse_current() const;
    bool equipment_bundle_complete() const;
    bool job_current() const;
    bool stack_member(std::uintptr_t stack, std::uintptr_t group) const;
    bool stack_idle(std::uintptr_t stack, std::uintptr_t expected_vtable,
                    std::uintptr_t expected_owner, bool allow_other_groups) const;
    bool groups_inactive() const;
    bool picker_stack_idle() const;
    std::uintptr_t base_ = 0;
    std::uint32_t thread_ = 0;
    std::uintptr_t origin_ = 0, operator_ = 0, warehouse_ = 0, top_ = 0;
    // A private provider is never registered in Frontend's ordinary-menu
    // array. Free it through the allocator that created it, after job release.
    std::uintptr_t resource_frontend_ = 0, allocator_ = 0;
    std::uintptr_t allocator_vtable_ = 0, allocator_free_ = 0, parent_owner_ = 0;
    // Separately owned reference; the factory output belongs to its caller.
    std::uintptr_t job_ = 0;
    std::uintptr_t picker_job_ = 0;
    std::int32_t picker_slot_ = 0;
    std::array<std::uint32_t,35> top_record_ids_{};
    std::array<std::uint32_t,35> refresh_record_ids_{};
    std::size_t top_record_count_ = 0;
    bool retiring_ = false, job_owned_ = false, picker_job_owned_ = false;
};

} // namespace ds2build::native
