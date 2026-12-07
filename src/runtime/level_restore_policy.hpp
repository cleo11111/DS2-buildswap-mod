#pragma once
#include <cstdint>
#include <string>

namespace ds2build::runtime {

// When to put the shared pricing level back after DS2 rebuilt SL from the
// attributes. Measured in game by polling the character: the game does this on
// loading AND 10..50 ms after some items are put on or taken
// off (switches to or from a build with Warlock Mask / Black Flamestone Dagger),
// with no reload. Every switch is a new profile revision, so a reset after one is
// expected and always restored. Resets at the very revision the last restore
// left mean the game keeps fighting the mod; each restore costs a native save.
class LevelRestorePolicy {
public:
    static constexpr std::uint64_t WindowMs = 30000, FirstRetryMs = 2000, MaxRetryMs = 30000;
    static constexpr unsigned MaxInARow = 3, MaxFailures = 6;

    // The level is right, or the character died: old failures say nothing now.
    void settled() { failures_ = 0; next_attempt_ = 0; }

    bool due(std::uint64_t now, const std::string& character, std::uint64_t revision) {
        if (character != character_ || revision != revision_) {
            character_ = character; revision_ = revision;
            in_a_row_ = 0; settled();
        }
        if (in_a_row_ && now - last_restore_ >= WindowMs) in_a_row_ = 0;
        return in_a_row_ < MaxInARow && failures_ < MaxFailures && now >= next_attempt_;
    }
    // revision_after: the profile revision that the restore itself committed.
    void restored(std::uint64_t now, std::uint64_t revision_after) {
        ++in_a_row_; last_restore_ = now; revision_ = revision_after; settled();
    }
    // Retry after 2, 4, 8, 16, 30 seconds, then only for a new revision.
    void failed(std::uint64_t now) {
        auto delay = FirstRetryMs << failures_;
        ++failures_; next_attempt_ = now + (delay < MaxRetryMs ? delay : MaxRetryMs);
    }
    bool paused() const { return in_a_row_ >= MaxInARow; }

private:
    std::string character_;
    std::uint64_t revision_ = 0, last_restore_ = 0, next_attempt_ = 0;
    unsigned in_a_row_ = 0, failures_ = 0;
};

// Gate of the immediate, RAM-only correction. It needs proof that this same loaded
// character already had the right level in this process; loading keeps using the
// journaled restore. The cap hands a game that never stops back to the policy.
class LevelReassertGate {
public:
    static constexpr unsigned MaxPerRevision = 20;
    void level_is_right(const std::string& character) { character_ = character; }
    void unloaded() { character_.clear(); }
    bool allowed(const std::string& character, std::uint64_t revision) {
        if (revision != revision_) { revision_ = revision; count_ = 0; }
        return !character_.empty() && character_ == character && count_ < MaxPerRevision;
    }
    // True for the first correction at this revision (the one worth logging).
    bool corrected() { return ++count_ == 1; }
private:
    std::string character_;
    std::uint64_t revision_ = 0;
    unsigned count_ = 0;
};

}  // namespace ds2build::runtime
