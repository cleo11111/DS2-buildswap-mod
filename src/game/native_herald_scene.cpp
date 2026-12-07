#include "native_herald_scene.hpp"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <array>
#include <cstring>

namespace ds2build::native {
namespace {
constexpr std::uintptr_t DynamicJobVtable = 0x10b02f0;
constexpr std::int32_t NormalLevelUpCode = 25;
constexpr std::uintptr_t DynamicJobFactory = 0x56b70;
bool copy(std::uintptr_t address,void* out,std::size_t length) {
    SIZE_T got=0;
    return address && out && ReadProcessMemory(GetCurrentProcess(),
        reinterpret_cast<void*>(address),out,length,&got) && got==length;
}
template<class T> T value(std::uintptr_t address) {
    T out{};copy(address,&out,sizeof out);return out;
}
Result fail(const char* reason) { return Result::failure(Error::AdapterFailure,reason); }
}

Result NativeHeraldScene::bind(std::uint32_t engine_thread_id) {
    IMAGE_DOS_HEADER dos{};IMAGE_NT_HEADERS64 nt{};
    constexpr std::uint8_t prefix[]{0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x6c,0x24,0x10,
                                   0x48,0x89,0x74,0x24,0x18,0x57,0x48,0x83,0xec,0x20};
    std::array<std::uint8_t,sizeof(prefix)> actual{};
    if(!base_ || !engine_thread_id || !copy(base_,&dos,sizeof dos) ||
       dos.e_magic!=IMAGE_DOS_SIGNATURE || dos.e_lfanew<=0 || dos.e_lfanew>0x1000 ||
       !copy(base_+dos.e_lfanew,&nt,sizeof nt) || nt.Signature!=IMAGE_NT_SIGNATURE ||
       nt.FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64 ||
       nt.FileHeader.TimeDateStamp!=1663233821u || nt.OptionalHeader.SizeOfImage!=30892032u ||
       !copy(base_+DynamicJobFactory,actual.data(),actual.size()) ||
       std::memcmp(actual.data(),prefix,actual.size()) ||
       value<std::uintptr_t>(base_+DynamicJobVtable)!=base_+0x1b2f0 ||
       value<std::uintptr_t>(base_+DynamicJobVtable+8)!=base_+0x56b10 ||
       value<std::uintptr_t>(base_+DynamicJobVtable+16)!=base_+0x2d870 ||
       value<std::uintptr_t>(base_+0x10b9ac0+8)!=base_+0xc5b40)
        return Result::failure(Error::VersionMismatch,"Native Herald opener executable profile differs");
    if(thread_ && thread_!=engine_thread_id)return fail("Native Herald opener was bound to another engine thread");
    thread_=engine_thread_id;return Result::success();
}
Result NativeHeraldScene::access() const {
    if(!base_ || !thread_)return fail("Native Herald opener is not bound");
    if(GetCurrentThreadId()!=thread_ || !adapter_.on_engine_thread())
        return fail("Native Herald navigation requires the observed game thread");
    return Result::success();
}
bool NativeHeraldScene::origin_current() const {
    if(!scene_ || !operator_ || !warehouse_)return false;
    const auto gm=value<std::uintptr_t>(base_+Profile::GameManager);
    const auto frontend=value<std::uintptr_t>(gm+0x22e0);
    const auto event=value<std::uintptr_t>(gm+0x70);
    const auto manager=value<std::uintptr_t>(event+0x50);
    if(!gm || !frontend || value<std::uintptr_t>(manager)!=base_+0x10c39e8 ||
       value<std::uint32_t>(manager+0x54)!=13 ||
       value<std::uintptr_t>(frontend+0x110)!=operator_ ||
       value<std::uintptr_t>(operator_)!=base_+0x10b99b8 ||
       value<std::uintptr_t>(operator_+0x10)!=scene_ ||
       value<std::uintptr_t>(scene_)!=base_+0x10b9908 ||
       value<std::uintptr_t>(scene_+0x30)!=base_+0x10b9958 ||
       warehouse_!=scene_+0xc0 || value<std::uintptr_t>(scene_+0xb0)!=warehouse_ ||
       value<std::uintptr_t>(warehouse_)!=base_+0x10b9aa8 ||
       value<std::uintptr_t>(warehouse_+0xf8)!=base_+0x10b9ac0 ||
       value<std::uintptr_t>(warehouse_+0x100)!=scene_)return false;
    const auto state=value<std::uintptr_t>(warehouse_+0x330);
    if(!state || value<std::uint32_t>(state)!=2)return false;
    GameSnapshot character;ds2build::Context context;
    return adapter_.read(character,context) && character.character_id==character_id_ && context.alive;
}
Result NativeHeraldScene::capture_job(std::uintptr_t warehouse,const NativeJobReference& reference) {
    auto result=access();if(!result)return result;
    if(job_current())return fail("A native Herald draft job is still active");
    GameSnapshot character;ds2build::Context context;
    result=adapter_.read(character,context);if(!result)return result;
    if(!warehouse || !reference.pointer || character.character_id.empty() || !context.alive)
        return fail("Native Herald pages require a loaded original NPC level-up request");
    const auto gm=value<std::uintptr_t>(base_+Profile::GameManager);
    const auto frontend=value<std::uintptr_t>(gm+0x22e0);
    operator_=value<std::uintptr_t>(frontend+0x110);
    scene_=value<std::uintptr_t>(operator_+0x10);
    warehouse_=warehouse;character_id_=character.character_id;job_=reference.pointer;
    if(!job_current() || value<std::uintptr_t>(job_+0x30)!=0 ||
       value<std::uint32_t>(job_+0x10)!=0){
        close();return fail("Native Herald request is not the unstepped normal job of its current NPC warehouse");
    }
    return Result::success();
}
bool NativeHeraldScene::job_current() const {
    return job_ && origin_current() && value<std::uintptr_t>(job_)==base_+DynamicJobVtable &&
        value<std::int32_t>(job_+8)>0 &&
        value<std::uint32_t>(job_+0x10)<=1 &&
        value<std::uintptr_t>(job_+0x18)==scene_+0x30 &&
        value<std::uintptr_t>(job_+0x20)==warehouse_+0xf8 &&
        value<std::int32_t>(job_+0x28)==NormalLevelUpCode;
}
std::uintptr_t NativeHeraldScene::style() const {
    return access() && job_current() ? scene_+0x30 : 0;
}
std::uintptr_t NativeHeraldScene::live_group() const {
    if(!access() || !job_current())return 0;
    const auto group=value<std::uintptr_t>(job_+0x30);
    if(!group || value<std::uintptr_t>(group)!=base_+Profile::LevelUpVtable ||
       !value<std::uint8_t>(group+0x1e) || value<std::uint8_t>(group+0x1db0)>1 ||
       adapter_.level_up_group()!=group)return 0;
    return group;
}
bool NativeHeraldScene::owns_group(std::uintptr_t group) const { return group && group==live_group(); }
bool NativeHeraldScene::pending() const {
    return access() && job_current() && value<std::uintptr_t>(job_+0x30)==0;
}
void NativeHeraldScene::close() {
    // This is borrowed metadata only. The native caller retains/releases the
    // returned job, and that job disposes its dynamically created LevelUp UI.
    operator_=scene_=warehouse_=job_=0;
    character_id_.clear();
}
} // namespace ds2build::native
