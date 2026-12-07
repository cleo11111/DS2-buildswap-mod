#pragma once
#include "native_adapter.hpp"
#include "native_menu.hpp"
#include <cstdint>
#include <string>

namespace ds2build::native {

// Captures the original normal LevelUp job returned by the production NPC
// request. Runtime may delay that owned job behind a native page selector,
// then return the same job from the chosen page's native callback. The job
// owns loading, stack Push/Pop and disposal; this helper only borrows it.
class NativeHeraldScene {
public:
    NativeHeraldScene(std::uintptr_t base,const NativeAdapter& adapter)
        :base_(base),adapter_(adapter) {}
    static constexpr std::uint32_t Request = 0xc68e0;
    using RequestFunction = NativeJobReference* (*)(void* warehouse,
        NativeJobReference* out,std::uint8_t event_content);
    static constexpr std::uint32_t LevelUpUpdate = 0xce350;
    using UpdateFunction = void (*)(void* group,float delta,std::uint8_t flag,
        const std::uint32_t* inputs);

    Result bind(std::uint32_t engine_thread_id);
    // Only after original Request returned for event_content25. The returned
    // job must be unstepped (group+30==0) and from this exact current warehouse.
    // No reference is taken or consumed: runtime retains the supplied owner.
    Result capture_job(std::uintptr_t warehouse,const NativeJobReference& original_owned_job);
    std::uintptr_t style() const;
    bool origin_current() const;
    std::uintptr_t live_group() const;
    bool owns_group(std::uintptr_t group) const;
    bool pending() const;
    void close();

private:
    Result access() const;
    bool job_current() const;
    std::uintptr_t base_ = 0;
    const NativeAdapter& adapter_;
    std::uint32_t thread_ = 0;
    std::uintptr_t operator_ = 0,scene_ = 0,warehouse_ = 0;
    // Borrowed from root's retained reference or the native command scheduler.
    // Runtime must close metadata before releasing its final held reference.
    std::uintptr_t job_ = 0;
    std::string character_id_;
};

} // namespace ds2build::native
