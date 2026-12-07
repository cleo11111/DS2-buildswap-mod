#pragma once
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace ds2build::runtime {

// Build profiles live outside the mod and game folders (default
// %LOCALAPPDATA%\BuildSwap-DS2), so deleting or updating the mod keeps them.
inline constexpr std::array<const wchar_t*, 3> ProfileFolders{
    L"shared-level-profiles", L"equipment-profiles", L"profiles"};

inline bool read_file(const std::filesystem::path& path, std::vector<char>& bytes) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) return false;
    bytes.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    return !stream.bad();
}

// One-time copy of profile folders left next to an older DLL. A folder that
// already exists at the destination is authoritative and is never merged or
// replaced; the source is never changed. Each folder is copied (with .pending
// journals) into a staging name, compared byte by byte, then renamed, so an
// interrupted copy cannot look like a complete profile set.
inline bool migrate_profiles(const std::filesystem::path& from, const std::filesystem::path& to,
                             std::string& detail) {
    namespace fs = std::filesystem;
    std::error_code ec;
    detail.clear();
    fs::create_directories(to, ec);
    if (ec || !fs::is_directory(to, ec)) { detail = "Cannot create the build data folder."; return false; }
    if (fs::equivalent(from, to, ec)) return true;
    for (const auto* name : ProfileFolders) {
        const auto source = from / name, target = to / name;
        const bool have_source = fs::is_directory(source, ec);
        ec.clear();
        const bool have_target = fs::exists(target, ec);
        if (ec) { detail = "Cannot inspect the build data folder."; return false; }
        if (!have_source || have_target) continue;
        auto staging = target; staging += L".migrating";
        fs::remove_all(staging, ec);  // only our own unfinished copy
        ec.clear(); fs::create_directories(staging, ec);
        if (ec) { detail = "Cannot create the profile staging folder."; return false; }
        std::size_t copied = 0;
        for (fs::directory_iterator entry(source, ec), end; !ec && entry != end; entry.increment(ec)) {
            if (!entry->is_regular_file()) continue;
            const auto destination = staging / entry->path().filename();
            std::vector<char> original, copy;
            if (!fs::copy_file(entry->path(), destination, ec) || ec ||
                !read_file(entry->path(), original) || !read_file(destination, copy) || original != copy) {
                detail = "A build profile could not be copied exactly."; return false;
            }
            ++copied;
        }
        if (ec) { detail = "Cannot list the old build profiles."; return false; }
        fs::rename(staging, target, ec);
        if (ec) { detail = "Cannot finish copying the build profiles."; return false; }
        detail += (detail.empty() ? "Copied " : ", ") + std::to_string(copied) + " file(s) of " + target.filename().string();
    }
    return true;
}

}  // namespace ds2build::runtime
