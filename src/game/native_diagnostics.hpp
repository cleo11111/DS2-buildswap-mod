#pragma once
#include <cstdint>
#include <filesystem>

namespace ds2build::native {

// MinHook must already be initialized. Installs telemetry for the verified
// native assertion backend and a first-chance fatal-exception observer.
// Appends to folder/NativeAssert.log and folder/NativeCrash.log. Assertions
// retain their original arguments, return value and termination behavior;
// exceptions always continue to the game's original exception handlers.
bool install_assert_diagnostics(std::uintptr_t base,
                                const std::filesystem::path& folder);

} // namespace ds2build::native
