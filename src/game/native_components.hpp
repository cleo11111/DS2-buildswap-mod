#pragma once
#include "../core/build_system.hpp"
#include <cstdint>
#include <initializer_list>
#include <set>
#include <string>

namespace ds2build::nativeui {

// Calls the original FE resource lookup and text setter. Bind only after the
// loader's exact executable verification and the observed game-thread hook.
// Binding performs no frontend calls or character writes.
class Components {
public:
    Result bind(std::uintptr_t game_base, std::uint32_t engine_thread_id);
    // native_scene is the loaded graphics resource (e.g. BonfireTop+D8), not
    // the FeComponentScene at BonfireTop+98. They have different vtables/ABI.
    Result find(std::uintptr_t native_scene, std::initializer_list<std::uint32_t> path,
                std::uintptr_t& component) const;
    Result set_text(std::uintptr_t text_component, const std::wstring& caption);

private:
    Result access() const;
    std::uintptr_t base_ = 0;
    std::uint32_t thread_ = 0;
    // Original FE virtual+0x140 borrows its caption pointer. Interned tree
    // nodes retain stable UTF-16 storage. This Components instance must outlive
    // every widget borrowing a caption; keep it in the module's persistent state.
    std::set<std::wstring> captions_;
};

} // namespace ds2build::nativeui
