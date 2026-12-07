#pragma once
#include "native_menu.hpp"
#include <array>
#include <atomic>
#include <cstdint>
#include <string>

namespace ds2build::native {

// Build-name input drawn by the game's own SoftKeyManager/SimpleEditBox (the
// keyboard path of character creation), placed over the empty first row of a
// native bonfire command dialog "Имя набора N" so the row acts as the frame.
// All calls run on the verified game thread (SaveTick or a dialog callback).
// Every RVA used here belongs to the supported EXE only (game_version.hpp).
class NativeNameEntry {
public:
    // First row of the bonfire command dialog in 1280x720 FE coordinates
    // (measured on screen: rows x120..455, first row y217..242). The
    // manager scales x by width/1280 and y by height/720.
    static constexpr std::array<std::int32_t, 4> Rect{128, 218, 452, 242};
    static constexpr std::int32_t MaxLength = 14;  // native character-name limit
    // The box opens only after Enter/Space/E/left mouse stayed up ReleaseMs:
    // SimpleEditBox finishes on the Enter character (B59726) of the selecting key.
    static constexpr unsigned long long ReleaseMs = 250;
    // Game DirectInput keyboard/mouse is cleared from begin() until the text is
    // taken and every key stayed up DrainMs (limit DrainLimitMs).
    static constexpr unsigned long long DrainMs = 150, DrainLimitMs = 10000;
    enum class Stage { Idle, WaitRelease, Editing, Done };

    explicit NativeNameEntry(std::uintptr_t base) : base_(base) {}
    NativeNameEntry(const NativeNameEntry&) = delete;
    NativeNameEntry& operator=(const NativeNameEntry&) = delete;
    // Exact SoftKeyManager prefixes and vtable, engine thread.
    Result bind(std::uint32_t engine_thread_id);
    // Dialog callback: start (or restart) entry for page; an open box is closed.
    Result begin(std::size_t page, const std::string& character);
    // SaveTick: opens the box after release, takes the text once it finishes.
    // `finished` is set on the tick the entry reaches Done.
    Result tick(bool& finished);
    // Close an open box without text (session left, bonfire closed).
    Result cancel();
    Stage stage() const { return stage_; }
    std::size_t page() const { return page_; }
    const std::string& character() const { return character_; }
    // Raw text returned by the native box (empty when cancelled/closed).
    const std::wstring& text() const { return text_; }
    void clear() { if (stage_ == Stage::Done) { stage_ = Stage::Idle; text_.clear(); } }
    bool input_blocked() const { return input_blocked_.load(std::memory_order_acquire); }
    // SaveTick. Returns true once, when the game input block has just ended.
    bool update_input_block();
    // Build-name alphabet: the native character-name table 15D6750 (A-Z a-z
    // 0-9 space) plus Cyrillic U+0400..U+045F and U+0490..U+0491 (Ґ ґ).
    static bool name_character(wchar_t c);
    static bool name_alphabet(const std::wstring& text);
    // While the build-name box is open, character filter B07C40 (only caller:
    // SimpleEditBox insert B720A2, which otherwise turns non-Latin into '*')
    // keeps name_character() input. Character creation is never open then.
    bool unicode_input() const { return unicode_input_.load(std::memory_order_acquire); }
    // FexCommandSelectJob of the build list, a build page and the name window.
    // One extra reference keeps each job readable; job+20 is its dialog and
    // job+28 its owner (the bonfire builder's FE style, gone with the bonfire).
    enum class Window : std::size_t { List = 0, Page = 1, Name = 2 };
    Result track(Window window, const NativeJobReference& job);
    // SaveTick: drop the extra reference of every window whose job finished
    // (state 2/3: 2C590 saw the dialog inactive and detached it), so a last-
    // reference destructor (2AE20, which detaches again through job+28) runs
    // while the owner exists. Holding the list past the bonfire visit would let
    // the next track() destroy it into a freed owner (access violation at
    // game+2AE5E).
    void release_finished();
    // Last references whose owner had changed: deliberately left undestroyed,
    // because destroying them would run into the freed owner.
    std::size_t abandoned() const { return abandoned_; }
    // Dialog step 1D990: while true, the runtime passes the same zeroed input
    // the game uses for a group with an active child, so rows ignore typing.
    bool suspends(const void* dialog) const;
    // Close windows with native CloseGroup 105B00 on SaveTick, one at a time
    // and only after the window above has finished: the name window, then (all)
    // the page and the stale list, so the reopened list shows the new name.
    void close_windows(bool all);
    // SaveTick. Returns a failure once if a window refuses to close.
    Result step_closing();

private:
    Result verify() const;
    std::uintptr_t manager() const;
    Result open();
    void finish(std::wstring text);
    void release(std::size_t slot);
    std::array<std::uintptr_t, 3> jobs_{};
    std::array<std::uintptr_t, 3> owners_{}, owner_vtables_{};
    std::size_t abandoned_ = 0;
    std::array<std::size_t, 3> closing_order_{};
    std::size_t closing_ = 0, closing_end_ = 0;
    bool close_called_ = false;
    unsigned long long close_called_at_ = 0;
    std::uintptr_t base_ = 0;
    std::uint32_t thread_ = 0;
    Stage stage_ = Stage::Idle;
    std::size_t page_ = 0;
    std::string character_;
    std::wstring text_;
    unsigned long long released_at_ = 0, done_at_ = 0, keys_up_since_ = 0;
    std::atomic<bool> input_blocked_{false};
    std::atomic<bool> unicode_input_{false};
};

} // namespace ds2build::native
