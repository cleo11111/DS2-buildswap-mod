#include "native_equipment_scene.hpp"
#include "native_adapter.hpp"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstring>

namespace ds2build::native {
namespace {
constexpr std::uintptr_t ImageSize = 30892032;
constexpr std::uintptr_t OperatorVtable = 0x10b3df8;
constexpr std::uintptr_t WarehouseVtable = 0x10b5da0;
constexpr std::uintptr_t MenuSceneVtable = 0x10b3d80;
constexpr std::uintptr_t BackgroundSceneVtable = 0x10b3db8;
constexpr std::uintptr_t GroupJobVtable = 0x10b0bd0;
bool copy(std::uintptr_t source, void* output, std::size_t length) {
    SIZE_T got = 0;
    return source && output && ReadProcessMemory(GetCurrentProcess(),
        reinterpret_cast<const void*>(source), output, length, &got) && got == length;
}
template<class T> T value(std::uintptr_t address) {
    T result{};
    return copy(address, &result, sizeof result) ? result : T{};
}
Result failure(const char* detail) { return Result::failure(Error::AdapterFailure, detail); }
}

Result NativeEquipmentScene::bind(std::uint32_t engine_thread_id) {
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    constexpr std::array<unsigned char, 16> FactoryPrefix{
        0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74,
        0x24, 0x10, 0x57, 0x48, 0x83, 0xec, 0x20, 0x49};
    std::array<unsigned char, FactoryPrefix.size()> actual{};
    if (!base_ || !engine_thread_id || !copy(base_, &dos, sizeof dos) ||
        dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 || dos.e_lfanew > 0x1000 ||
        !copy(base_ + static_cast<std::uintptr_t>(dos.e_lfanew), &nt, sizeof nt) ||
        nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt.FileHeader.TimeDateStamp != 1663233821u || nt.OptionalHeader.SizeOfImage != ImageSize ||
        !copy(base_ + OpenGroupJob, actual.data(), actual.size()) || actual != FactoryPrefix ||
        value<std::uintptr_t>(base_ + 0x10bac78) != base_ + 0x1baf0 ||
        value<std::uintptr_t>(base_ + 0x10bac78 + 8) != base_ + 0x1bae0)
        return Result::failure(Error::VersionMismatch, "Native Equipment scene executable profile differs");
    constexpr std::array<std::uint8_t,9> ActivatePrefix{0x40,0x53,0x48,0x83,0xec,0x20,0x48,0x8b,0x01};
    std::array<std::uint8_t,ActivatePrefix.size()> activate{};
    if(!copy(base_+0x1060b0,activate.data(),activate.size()) || activate!=ActivatePrefix ||
       value<std::uintptr_t>(base_+0x10b4ae0)!=base_+0x1b2f0 ||
       value<std::uintptr_t>(base_+0x10b4ae8)!=base_+0x8dd30 ||
       value<std::uintptr_t>(base_+EquipmentTopVtable+0xd8)!=base_+0x98e20 ||
       value<std::uintptr_t>(base_+EquipmentTopVtable+0xd0)!=base_+0x96b80)
        return Result::failure(Error::VersionMismatch,"Native picker lifetime/graphics recovery profile differs");
    if (thread_ && thread_ != engine_thread_id)
        return failure("Native Equipment scene was bound to another engine thread");
    // The executable's CRT initializes these descriptors before mod loading.
    // 93220/98CF0 bind only descriptors whose root hash (+8) is nonzero.
    // Binding assigns consecutive IDs from22; refresh reads descriptor+10.
    // Verify both routes agree, rather than treating the35 loop indexes asIDs.
    std::array<std::uint32_t,35> record_ids{};
    std::array<std::uint32_t,35> refresh_ids{};
    std::size_t record_count=0;
    for(std::size_t i=0;i<record_ids.size();++i) {
        auto descriptor=value<std::uintptr_t>(base_+0x1561ef0+i*8);
        if(!descriptor)descriptor=base_+0x1562010;
        std::array<std::uint32_t,5> fields{};
        if(descriptor<base_ || descriptor>base_+ImageSize-sizeof(fields) ||
           !copy(descriptor,fields.data(),sizeof fields))
            return failure("Native equipment slot descriptor is unavailable");
        if(fields[4]>=50)return failure("Native equipment refresh record ID differs");
        refresh_ids[i]=fields[4];
        if(!fields[2])continue;
        const auto expected=static_cast<std::uint32_t>(22+record_count);
        if(fields[4]!=expected)return failure("Native equipment slot record ID differs");
        record_ids[record_count++]=expected;
    }
    if(!record_count)return failure("Native equipment slot descriptors are not initialized");
    top_record_ids_=record_ids;refresh_record_ids_=refresh_ids;top_record_count_=record_count;
    thread_ = engine_thread_id;
    return Result::success();
}

Result NativeEquipmentScene::access() const {
    if (!base_ || !thread_) return failure("Native Equipment scene is not bound");
    if (GetCurrentThreadId() != thread_) return failure("Native Equipment scene requires the observed game thread");
    return Result::success();
}

bool NativeEquipmentScene::origin_current() const {
    if (!origin_ || !base_ || !thread_ || GetCurrentThreadId() != thread_) return false;
    const auto gm = value<std::uintptr_t>(base_ + Profile::GameManager);
    const auto event = value<std::uintptr_t>(gm + 0x70);
    const auto menu = value<std::uintptr_t>(event + 0x50);
    const auto frontend = value<std::uintptr_t>(gm + 0x22e0);
    const auto outer = value<std::uintptr_t>(frontend + 0xe0);
    if (!gm || !event || !menu || !frontend || !outer ||
        value<std::uintptr_t>(menu) != base_ + 0x10c39e8 ||
        value<std::uint32_t>(menu + 0x54) != 10 ||
        value<std::uintptr_t>(outer) != base_ + 0x10babc8 ||
        value<std::uintptr_t>(outer + 0x58) != origin_ ||
        value<std::uintptr_t>(origin_) != base_ + 0x10bac28 ||
        value<std::uintptr_t>(origin_ + 0x30) != base_ + 0x10bac78)
        return false;
    const auto window = value<std::uintptr_t>(origin_ + 0x3038);
    return value<std::uintptr_t>(origin_ + 0x38) ||
        (window && value<std::uint8_t>(window + 0x56));
}

bool NativeEquipmentScene::warehouse_current() const {
    if (!operator_ || !warehouse_ || !top_) return false;
    const auto gm = value<std::uintptr_t>(base_ + Profile::GameManager);
    const auto frontend = value<std::uintptr_t>(gm + 0x22e0);
    const auto scene = value<std::uintptr_t>(operator_ + 0xd18);
    const auto resource_scene = value<std::uintptr_t>(scene + 8);
    // The original Frontend destroys its Ingame operator when entering a
    // bonfire. This independent native allocation owns the required warehouse
    // and graphics resources without replacing the live bonfire operator.
    return gm && frontend && frontend==resource_frontend_ &&
        value<std::uintptr_t>(operator_) == base_ + OperatorVtable &&
        warehouse_ == operator_ + 0xd38 &&
        value<std::uintptr_t>(warehouse_) == base_ + WarehouseVtable &&
        value<std::uintptr_t>(warehouse_ + 0xa290) == operator_ &&
        value<std::uintptr_t>(warehouse_ + 0x7258) &&
        value<std::uintptr_t>(warehouse_ + 0x7268) &&
        scene && value<std::uintptr_t>(scene) == base_ + MenuSceneVtable &&
        value<std::uintptr_t>(scene + 0x18) == warehouse_ &&
        top_ == warehouse_ + 0xf8 &&
        value<std::uintptr_t>(top_) == base_ + EquipmentTopVtable &&
        value<std::uintptr_t>(top_ + 0x70) == top_ &&
        value<std::uintptr_t>(top_ + 0xd0) == warehouse_ &&
        value<std::uintptr_t>(top_ + 0x578) == warehouse_ &&
        value<std::uintptr_t>(top_ + 0x58) == base_ + 0x10b4a38 &&
        value<std::uintptr_t>(top_ + 0x38) &&
        value<std::uint32_t>(top_ + 0x40) == 28 &&
        resource_scene && value<std::uintptr_t>(resource_scene) == base_ + 0x11d6420;
}

Result NativeEquipmentScene::prepare(std::uintptr_t bonfire_child) {
    auto result=access();if(!result)return result;
    if(retiring_) {
        result=retire();if(!result)return result;
        if(retiring_)return failure("The previous equipment screen still has native references");
    }
    if(job_)return failure("An equipment execution job is still reserved");
    origin_=bonfire_child;
    if(!origin_current())return failure("Equipment resources require the current production bonfire");
    const auto gm=value<std::uintptr_t>(base_+Profile::GameManager);
    const auto frontend=value<std::uintptr_t>(gm+0x22e0);
    if(operator_) {
        if(frontend!=resource_frontend_)return failure("Equipment resource frontend changed; restart this diagnostic session");
        return Result::success();
    }
    struct NativeFunction {std::uint32_t rva;const char* prefix;std::size_t size;};
    const NativeFunction functions[]{
        {0x8A130,"\x48\x89\x5C\x24\x08\x48\x89\x74\x24\x10\x57\x48\x83\xEC\x20",15},
        {0x8AAC0,"\x40\x53\x48\x83\xEC\x20\x48\x8B\xD9\x48\x83\xC1\x70",13},
        {0x8AD60,"\x40\x57\x48\x83\xEC\x60\x48\x8B\xF9",9}};
    for(const auto& function:functions) {
        std::array<std::uint8_t,16> bytes{};
        if(!copy(base_+function.rva,bytes.data(),function.size) ||
           std::memcmp(bytes.data(),function.prefix,function.size))
            return Result::failure(Error::VersionMismatch,"Native equipment resource function differs");
    }
    using Allocator=void*(*)();using Allocate=void*(*)(std::size_t,std::size_t,void*);
    using Construct=void*(*)(void*);using Initialize=void(*)(void*);
    auto* allocator=reinterpret_cast<Allocator>(base_+0x46BD0)();
    if(!allocator)return failure("The original frontend allocator is unavailable");
    const auto allocator_vtable=value<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(allocator));
    const auto free_function=value<std::uintptr_t>(allocator_vtable+0x68);
    if(allocator_vtable!=base_+0x10d2f78 || free_function!=base_+0x278650 ||
       value<std::uintptr_t>(allocator_vtable+0x50)!=base_+0x277c70 ||
       value<std::uintptr_t>(base_+OperatorVtable)!=base_+0x8A5F0 ||
       value<std::uintptr_t>(base_+GroupJobVtable)!=base_+0x1B2F0)
        return failure("The native equipment allocator/destructor profile differs");
    auto* storage=reinterpret_cast<Allocate>(base_+0x833320)(0xAFE0,8,allocator);
    if(!storage)return failure("Cannot allocate the native equipment resource provider");
    operator_=reinterpret_cast<std::uintptr_t>(reinterpret_cast<Construct>(base_+0x8A130)(storage));
    allocator_=reinterpret_cast<std::uintptr_t>(allocator);
    allocator_vtable_=allocator_vtable;allocator_free_=free_function;
    resource_frontend_=frontend;warehouse_=operator_+0xD38;top_=warehouse_+0xF8;
    if(operator_!=reinterpret_cast<std::uintptr_t>(storage) ||
       value<std::uintptr_t>(operator_)!=base_+OperatorVtable ||
       value<std::uintptr_t>(warehouse_)!=base_+WarehouseVtable ||
       value<std::uintptr_t>(top_)!=base_+EquipmentTopVtable ||
       value<std::uintptr_t>(warehouse_+0xA290)!=operator_)
        return failure("The native equipment constructor returned a different owner layout");
    // Bonfire and Ingame normally exclude each other. Their shared fixed
    // FeResource pool has only ~294KB left at this bonfire: the 285088-byte
    // first FLO fits, then B00D20 rejects both subsequent layouts. The native
    // bundle parser still returns success, leaving index2 absent. Use the
    // existing native FeDynamicSystem allocator for this additional bundle.
    // 26BC0 explicitly accepts proxy+28; 265A0 passes it to AF6A10 (B0).
    // B010D0 frees the layouts through that same allocator. This allocator
    // belongs to the engine, so cached resources may safely outlive us.
    const auto proxy=operator_+0x30;
    if(value<std::uintptr_t>(proxy)!=base_+0x10aee38 ||
       value<std::uintptr_t>(proxy+8) || value<std::uintptr_t>(proxy+0x18) ||
       value<std::uintptr_t>(proxy+0x28) || value<std::uint32_t>(proxy+0x30)!=2 ||
       value<std::uint32_t>(proxy+0x34)!=0 || value<std::uint32_t>(proxy+0x38)!=1)
        return failure("The unrequested native equipment resource proxy differs");
    std::memcpy(reinterpret_cast<void*>(proxy+0x28),&allocator_,sizeof allocator_);
    reinterpret_cast<Initialize>(base_+0x8AAC0)(reinterpret_cast<void*>(operator_));
    return Result::success();
}

Result NativeEquipmentScene::step_resources() {
    auto result=access();if(!result)return result;
    if(!operator_)return Result::success();
    if(retiring_)return retire();
    const auto gm=value<std::uintptr_t>(base_+Profile::GameManager);
    if(value<std::uintptr_t>(gm+0x22e0)!=resource_frontend_ ||
       value<std::uintptr_t>(operator_)!=base_+OperatorVtable)
        return failure("Native equipment resource owner changed");
    if(!origin_current() || resources_ready())return Result::success();
    const auto handle=value<std::uintptr_t>(operator_+0x38);
    if(handle && value<std::uint32_t>(handle+0x34)==2 && !equipment_bundle_complete())
        return failure("Native equipment archive is incomplete; refusing to activate a partial menu");
    // This is solely the resource-load half of the original operator update.
    // It never executes Ingame's ordinary-menu input/update (8AB80).
    using Setup=void(*)(void*);
    reinterpret_cast<Setup>(base_+0x8AD60)(reinterpret_cast<void*>(operator_));
    return Result::success();
}

bool NativeEquipmentScene::resources_ready() const {
    if (!operator_ || !equipment_bundle_complete() ||
        value<std::uint8_t>(operator_+0xD31)!=1 || !warehouse_current()) return false;
    for (const auto offset : {0xd20u,0xd28u}) {
        const auto scene=value<std::uintptr_t>(operator_+offset);
        const auto graphics=value<std::uintptr_t>(scene+8);
        if (!scene || value<std::uintptr_t>(scene)!=base_+BackgroundSceneVtable ||
            value<std::uintptr_t>(scene+0x18)!=warehouse_ || !graphics ||
            value<std::uintptr_t>(graphics)!=base_+0x11d6420) return false;
    }
    // Top+8 is intentionally null before the first original group Push.
    // Push -> 1060B0 -> 98E20 -> 99A50 binds its graphics. Operator+100 is
    // the first ordinary-menu stack member, which is absent at a bonfire.
    return true;
}

bool NativeEquipmentScene::equipment_bundle_complete() const {
    if(!operator_)return false;
    const auto handle=value<std::uintptr_t>(operator_+0x38);
    if(!handle || value<std::uintptr_t>(handle)!=base_+0x11d67b8 ||
       value<std::uint32_t>(handle+0x34)!=2)return false;
    const auto begin=value<std::uintptr_t>(handle+0xf0);
    const auto end=value<std::uintptr_t>(handle+0xf8);
    std::array<std::uintptr_t,3> layouts{};
    if(!begin || end<begin || end-begin!=sizeof layouts ||
       !copy(begin,layouts.data(),sizeof layouts))return false;
    return std::all_of(layouts.begin(),layouts.end(),[](auto layout){return layout!=0;});
}

bool NativeEquipmentScene::job_current() const {
    return job_ && value<std::uintptr_t>(job_) == base_ + GroupJobVtable &&
        value<std::int32_t>(job_ + 8) > 0 &&
        value<std::uintptr_t>(job_ + 0x18) == parent_stack() &&
        value<std::uintptr_t>(job_ + 0x20) == top_;
}

bool NativeEquipmentScene::stack_member(std::uintptr_t stack, std::uintptr_t group) const {
    if (!stack || !group || value<std::uintptr_t>(stack + 0x18) !=
        value<std::uintptr_t>(group + 0x10)) return false;
    const auto count = value<std::uint64_t>(stack + 0x68);
    if (!count || count > 8) return false;
    for (std::uint64_t i = 0; i < count; ++i) {
        if (value<std::uintptr_t>(stack + 0x20 + i * 8) == group)
            return value<std::uint64_t>(stack + 0x68) == count &&
                value<std::uintptr_t>(stack + 0x20 + i * 8) == group;
    }
    return false;
}

bool NativeEquipmentScene::stack_idle(std::uintptr_t stack, std::uintptr_t expected_vtable,
                                      std::uintptr_t expected_owner, bool allow_other_groups) const {
    std::uintptr_t vtable=0,owner=0;
    std::uint64_t count=0;
    if(!copy(stack,&vtable,sizeof vtable) ||
       vtable!=base_+expected_vtable ||
       !copy(stack+0x18,&owner,sizeof owner) || owner!=expected_owner ||
       !copy(stack+0x68,&count,sizeof count) || count>8 || (!allow_other_groups && count))return false;
    std::array<std::uintptr_t,8> groups{};
    if(count && !copy(stack+0x20,groups.data(),count*sizeof(groups[0])))return false;
    for(std::uint64_t i=0;i<count;++i)if(groups[i]==top_)return false;
    return true;
}

bool NativeEquipmentScene::groups_inactive() const {
    constexpr std::array<std::uintptr_t,13> offsets{
        0xf8,0x3b90,0x5af0,0x5f40,0x6388,0x6510,0x6838,
        0x6980,0x6c48,0x6f10,0x6f60,0x6fb8,0x7108};
    for(const auto registry:{0x7270u,0x7348u}) {
        std::array<std::uintptr_t,27> groups{};
        if(!copy(warehouse_+registry,groups.data(),sizeof groups))return false;
        for(const auto group:groups) {
            if(!group)continue;
            bool embedded=false;
            for(const auto offset:offsets)if(group==warehouse_+offset)embedded=true;
            std::uint8_t active=1;
            if(!embedded || !copy(group+0x1e,&active,sizeof active) || active)return false;
        }
    }
    return true;
}

Result NativeEquipmentScene::open(std::uintptr_t bonfire_child, NativeJobReference& out) {
    auto result = access(); if (!result) return result;
    if (out.pointer) return failure("Native Equipment output already owns a job");
    if(job_)return failure("A native Equipment draft session is already reserved");
    result=prepare(bonfire_child);if(!result)return result;
    result=step_resources();if(!result)return result;
    if (!origin_current() || !resources_ready()) {
        close();
        return failure("Native equipment resources are still loading; reopen the equipment action");
    }
    if (value<std::uint8_t>(top_ + 0x1e) ||
        value<std::uint64_t>(parent_stack() + 0x68) >= 8 ||
        value<std::uint64_t>(top_ + 0x58 + 0x68) != 0) {
        close();
        return failure("Original Equipment group is still active in another native menu");
    }
    using CreateJob = NativeJobReference* (*)(NativeJobReference*, void*, void*);
    if(!copy(parent_stack()+0x18,&parent_owner_,sizeof parent_owner_))
        return failure("Cannot capture the equipment job's native stack owner");
    reinterpret_cast<CreateJob>(base_ + OpenGroupJob)(
        &out, reinterpret_cast<void*>(parent_stack()), reinterpret_cast<void*>(top_));
    job_ = out.pointer;
    // The factory's returned reference is still valid here. Retain our own
    // reference before allowing any native caller to tick/release its output.
    if(job_ && value<std::uintptr_t>(job_)==base_+GroupJobVtable &&
       value<std::int32_t>(job_+8)>0) {
        using AddReference=std::int32_t(*)(void*);
        reinterpret_cast<AddReference>(base_+0x833650)(reinterpret_cast<void*>(job_+8));
        job_owned_=true;
    } else {
        // An unexpected factory result has no proven lifetime. Keep the
        // provider reserved rather than destroy a possible live job target.
        retiring_=true;
        return failure("Native Equipment factory returned an unexpected job owner");
    }
    if (!job_current() || value<std::uint8_t>(job_ + 0x28) != 0) {
        close();
        // The supplied output remains the caller's owned native reference,
        // including a failure, so its normal FeJob cleanup still applies.
        return failure("Original Equipment factory did not return the expected inactive group job");
    }
    return Result::success();
}

bool NativeEquipmentScene::owns_top(std::uintptr_t group) const {
    return group && group == top_ && origin_current() && warehouse_current() &&
        job_current() && value<std::uint8_t>(job_ + 0x28) == 1 &&
        value<std::uint8_t>(top_ + 0x1e) == 1 &&
        // Bonfire's verified root stack has a null container owner. Native
        // 1BAF0/23E90 copies that exact value, not the primary scene address.
        value<std::uintptr_t>(top_ + 0x10) == value<std::uintptr_t>(parent_stack() + 0x18) &&
        stack_member(parent_stack(), top_);
}

bool NativeEquipmentScene::top_graphics_ready(std::uintptr_t group) const {
    const auto graphics=value<std::uintptr_t>(group+8);
    if(!owns_top(group) || !graphics || value<std::uintptr_t>(graphics)!=base_+0x11d6420 ||
       !top_record_count_ || value<std::uint64_t>(group+0x4d8)!=top_record_count_)return false;
    std::array<std::uint32_t,35> bound_ids{};
    // D8 creates graphics before D0 binds their borrowed slot widgets. The
    // 98B00 reset and final 93220/98CF0 ID list distinguish that partial state.
    if(!copy(group+0xd8,bound_ids.data(),top_record_count_*sizeof(bound_ids[0])) ||
       !std::equal(top_record_ids_.begin(),top_record_ids_.begin()+top_record_count_,bound_ids.begin()))return false;
    // 97150 also visits null/fallback descriptors. Check every record that
    // native refresh can reach, including optional widgets; a borrowed widget
    // whose first pointer became heap data must never reach virtual+C8.
    std::array<std::uintptr_t,50*11> records{};
    std::array<bool,50> checked{};
    if(!copy(warehouse_+0x7428,records.data(),sizeof records))return false;
    for(const auto id:refresh_record_ids_) {
        if(id>=checked.size())return false;
        if(checked[id])continue;
        checked[id]=true;
        for(const auto field:{2u,4u,6u,7u,8u}) {
            const auto widget=records[id*11+field];
            if(!widget)continue;
            const auto vtable=value<std::uintptr_t>(widget);
            if(vtable<base_ || vtable>base_+ImageSize-0xd0)return false;
            const auto method=value<std::uintptr_t>(vtable+0xc8);
            if(method<base_ || method>=base_+ImageSize)return false;
        }
    }
    return true;
}

std::uintptr_t NativeEquipmentScene::live_top() const {
    return owns_top(top_) ? top_ : 0;
}

bool NativeEquipmentScene::owns_picker(std::uintptr_t group) const {
    return group && owns_top(top_) && value<std::uintptr_t>(group) == base_ + ItemPickerVtable &&
        value<std::uint8_t>(group + 0x1e) == 1 &&
        value<std::uintptr_t>(group + 0x68) == group &&
        value<std::uintptr_t>(group + 0x1ff0) == group + 0x50 &&
        value<std::uintptr_t>(group + 0x2010) == base_ + 0x10b4468 &&
        value<std::uintptr_t>(group + 0x2028) == warehouse_ &&
        value<std::uintptr_t>(group + 0x10) == top_ &&
        stack_member(top_ + 0x58, group);
}

bool NativeEquipmentScene::picker_stack_idle() const {
    std::uintptr_t vtable=0,owner=0,running=1,queued=1;
    std::uint64_t count=1;
    return top_ && copy(top_+0x58,&vtable,sizeof vtable) && vtable==base_+0x10b4a38 &&
        copy(top_+0x60,&running,sizeof running) && !running &&
        copy(top_+0x68,&queued,sizeof queued) && !queued &&
        copy(top_+0x70,&owner,sizeof owner) && owner==top_ &&
        copy(top_+0xc0,&count,sizeof count) && !count;
}

Result NativeEquipmentScene::track_picker_job(std::uintptr_t job,std::uintptr_t parent_stack,
                                             std::uintptr_t warehouse,std::int32_t slot) {
    auto result=access();if(!result)return result;
    if(picker_job_) {
        PickerJobSnapshot previous{};
        if(picker_job_snapshot(previous) && previous.state==2 && top_graphics_ready(top_)) {
            result=release_picker_job();if(!result)return result;
        }
        if(picker_job_)return failure("The previous native picker still owns a diagnostic reference");
    }
    if(!owns_top(top_) || warehouse!=warehouse_ || parent_stack!=top_+0x58 ||
       slot<0 || slot>=35 || !job || value<std::uintptr_t>(job)!=base_+0x10b4ae0 ||
       value<std::int32_t>(job+8)<=0 || value<std::uint32_t>(job+0x10)>1 ||
       value<std::uintptr_t>(job+0xc8)!=parent_stack ||
       value<std::uintptr_t>(job+0xd0)!=warehouse || value<std::int32_t>(job+0xc0)!=slot)
        return failure("Native item-picker factory output has no matching draft owner");
    picker_job_=job;picker_slot_=slot;picker_job_owned_=true;
    PickerJobSnapshot snapshot{};
    if(!picker_job_snapshot(snapshot)) {
        picker_job_=0;picker_job_owned_=false;
        return failure("Native item-picker factory child/proxy layout differs");
    }
    using RetainReference=std::int32_t(*)(void*);
    reinterpret_cast<RetainReference>(base_+0x833650)(reinterpret_cast<void*>(job+8));
    return Result::success();
}

bool NativeEquipmentScene::picker_job_snapshot(PickerJobSnapshot& out) const {
    out={};
    if(!access() || !picker_job_owned_ || !picker_job_ || !warehouse_current())return false;
    const auto job=picker_job_;
    PickerJobSnapshot current{};current.job=job;current.proxy=job+0x70;
    std::uintptr_t vt=0,stack=0,warehouse=0,proxy_ref=0,creator=0;
    if(!copy(job,&vt,sizeof vt) || vt!=base_+0x10b4ae0 ||
       !copy(job+8,&current.refs,sizeof current.refs) || current.refs<=0 || current.refs>64 ||
       !copy(job+0x10,&current.state,sizeof current.state) || current.state>3 ||
       !copy(job+0x18,&current.current_child,sizeof current.current_child) ||
       !copy(job+0x60,&current.child_count,sizeof current.child_count) || current.child_count!=3 ||
       current.current_child>current.child_count ||
       !copy(job+0x20,current.children.data(),sizeof current.children) ||
       !copy(job+0x68,&creator,sizeof creator) || creator!=base_+0x10b4b08 ||
       !copy(job+0xb0,&proxy_ref,sizeof proxy_ref) || proxy_ref!=current.proxy ||
       !copy(job+0xc0,&current.slot,sizeof current.slot) || current.slot!=picker_slot_ ||
       !copy(job+0xc8,&stack,sizeof stack) || stack!=top_+0x58 ||
       !copy(job+0xd0,&warehouse,sizeof warehouse) || warehouse!=warehouse_)return false;
    constexpr std::array<std::uintptr_t,3> types{0x10b52e8,0x10ae898,0x10b02f0};
    for(std::size_t i=0;i<current.children.size();++i) {
        const auto child=current.children[i];
        if(!child || !copy(child,&vt,sizeof vt) || vt!=base_+types[i] ||
           !copy(child+0x10,&current.child_states[i],sizeof current.child_states[i]) ||
           current.child_states[i]>3)return false;
    }
    if(value<std::uintptr_t>(current.children[0]+0x18)!=base_+0x998a0 ||
       value<std::uintptr_t>(current.children[0]+0x20)!=warehouse_ ||
       value<std::uintptr_t>(current.children[1]+0x20)!=current.proxy ||
       value<std::uintptr_t>(current.children[2]+0x18)!=stack ||
       value<std::uintptr_t>(current.children[2]+0x20)!=job+0x68 ||
       value<std::uintptr_t>(current.proxy)!=base_+0x10aee38 ||
       !copy(current.proxy+0x30,&current.resource_kind,sizeof current.resource_kind) ||
       !copy(current.proxy+0x34,&current.resource_index,sizeof current.resource_index) ||
       !copy(current.proxy+0x38,&current.loading_style,sizeof current.loading_style) ||
       current.resource_kind!=2 || current.resource_index!=2 || current.loading_style!=1 ||
       !copy(current.proxy+8,&current.handle,sizeof current.handle) ||
       !copy(current.proxy+0x18,&current.secondary_handle,sizeof current.secondary_handle))return false;
    current.picker_group=value<std::uintptr_t>(current.children[2]+0x30);
    if(current.handle) {
        current.handle_readable=copy(current.handle+0x34,&current.handle_state,sizeof current.handle_state);
        std::uintptr_t begin=0,end=0;
        if(current.handle_readable && copy(current.handle+0xf0,&begin,sizeof begin) &&
           copy(current.handle+0xf8,&end,sizeof end) && end>=begin && end-begin<=0x10000 &&
           (end-begin)%8==0 && (begin || end==0)) {
            current.archive_count=(end-begin)/8;current.archive_readable=true;
            if(current.resource_index<current.archive_count)
                current.archive_readable=copy(begin+current.resource_index*8,
                    &current.archive_entry,sizeof current.archive_entry);
        }
    }
    if(current.secondary_handle)
        current.secondary_readable=copy(current.secondary_handle+0x34,&current.secondary_state,
                                       sizeof current.secondary_state);
    out=current;return true;
}

bool NativeEquipmentScene::picker_recovery_ready() const {
    PickerJobSnapshot snapshot{};
    std::uintptr_t graphics=1;
    if(!picker_job_snapshot(snapshot) || snapshot.state!=3 || snapshot.refs!=1 ||
       snapshot.child_states[0]!=2 || !owns_top(top_) || !picker_stack_idle() ||
       !copy(top_+8,&graphics,sizeof graphics) || graphics)return false;
    // The failed child must be the resource wrapper or its following request.
    // Terminal2/3 alone, or a timer, never authorizes activation.
    return (snapshot.current_child==1 && snapshot.child_states[1]==3) ||
           (snapshot.current_child==2 && snapshot.child_states[1]==2 && snapshot.child_states[2]==3);
}

Result NativeEquipmentScene::release_picker_job() {
    auto result=access();if(!result)return result;
    if(!picker_job_)return Result::success();
    PickerJobSnapshot snapshot{};
    if(!picker_job_snapshot(snapshot))return failure("Held native picker identity changed; release refused");
    if(snapshot.state<2 || snapshot.refs!=1 || !picker_stack_idle())return Result::success();
    using ReleaseReference=std::int32_t(*)(void*);
    const auto previous=reinterpret_cast<ReleaseReference>(base_+0x833690)(reinterpret_cast<void*>(picker_job_+8));
    if(previous!=1)return failure("Native picker reference changed during explicit release");
    using ReleaseJob=void(*)(void*);
    reinterpret_cast<ReleaseJob>(base_+0x1b2f0)(reinterpret_cast<void*>(picker_job_));
    picker_job_=0;picker_job_owned_=false;picker_slot_=0;
    return Result::success();
}

bool NativeEquipmentScene::pending() const {
    return origin_current() && warehouse_current() && job_current() &&
        value<std::uint32_t>(job_+0x10)<=1 && value<std::uint8_t>(job_ + 0x28) == 0;
}

bool NativeEquipmentScene::completed() const {
    std::uint32_t state=0;
    std::uint8_t active=1;
    return job_owned_ && job_current() && warehouse_current() &&
        copy(job_+0x10,&state,sizeof state) && (state==2 || state==3) &&
        copy(top_+0x1e,&active,sizeof active) && !active &&
        stack_idle(parent_stack(),0x10bac78,parent_owner_,true) &&
        stack_idle(top_+0x58,0x10b4a38,top_,false);
}

void NativeEquipmentScene::close() {
    // Do not abandon our reference while the native command chain may still
    // tick it. A completed Run can still dereference its target group.
    retiring_=operator_!=0;
}

Result NativeEquipmentScene::retire() {
    auto result=access();if(!result)return result;
    if(!retiring_ || !operator_)return Result::success();
    if(picker_job_) {
        result=release_picker_job();if(!result)return result;
        if(picker_job_)return Result::success();
    }
    if(value<std::uintptr_t>(operator_)!=base_+OperatorVtable ||
       value<std::uintptr_t>(warehouse_)!=base_+WarehouseVtable ||
       value<std::uintptr_t>(top_)!=base_+EquipmentTopVtable)
        return failure("Retired equipment provider identity changed; destruction refused");
    std::uint8_t top_active=1,quit_active=1;
    std::uintptr_t ordinary_job=1;
    if(!copy(top_+0x1e,&top_active,sizeof top_active) ||
       !copy(warehouse_+0x6fd6,&quit_active,sizeof quit_active) ||
       !copy(operator_+0xe8,&ordinary_job,sizeof ordinary_job))
        return failure("Cannot inspect retired equipment provider state");
    if(top_active || quit_active || ordinary_job || !groups_inactive() ||
       !stack_idle(top_+0x58,0x10b4a38,top_,false))
        return Result::success();
    if(job_) {
        if(!job_owned_ || !completed() || value<std::int32_t>(job_+8)!=1)return Result::success();
        using ReleaseReference=std::int32_t(*)(void*);
        const auto previous=reinterpret_cast<ReleaseReference>(base_+0x833690)(reinterpret_cast<void*>(job_+8));
        if(previous!=1)return failure("Equipment job ownership changed during retirement");
        using ReleaseJob=void(*)(void*);
        reinterpret_cast<ReleaseJob>(base_+0x1b2f0)(reinterpret_cast<void*>(job_));
        job_=0;job_owned_=false;
    }
    const auto allocator_vtable=value<std::uintptr_t>(allocator_);
    const auto free_function=value<std::uintptr_t>(allocator_vtable+0x68);
    if(!allocator_ || allocator_vtable!=allocator_vtable_ || free_function!=allocator_free_)
        return failure("Retired provider allocator identity changed; destruction refused");
    using Destroy=void*(*)(void*,std::uint32_t);
    using Free=void(*)(void*,void*);
    // The flags-1 path uses CRT delete and is incompatible with 833320.
    // Empty ordinary-job/Quit guards also avoid the destructor's save branch.
    reinterpret_cast<Destroy>(base_+0x8a5f0)(reinterpret_cast<void*>(operator_),0);
    reinterpret_cast<Free>(free_function)(reinterpret_cast<void*>(allocator_),reinterpret_cast<void*>(operator_));
    origin_=operator_=warehouse_=top_=resource_frontend_=allocator_=0;
    allocator_vtable_=allocator_free_=parent_owner_=0;
    retiring_=false;
    return Result::success();
}

} // namespace ds2build::native
