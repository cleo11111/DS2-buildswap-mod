#include "native_name_entry.hpp"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstring>

namespace ds2build::native {
namespace {
constexpr std::uintptr_t ManagerRoot = 0x16751f8, ManagerVtable = 0x11d7000;
constexpr std::uintptr_t Setup = 0xb0b410, Cancel = 0xb0b3b0, Status = 0xb0b4a0;
constexpr std::uintptr_t GetText = 0xb0b590, Open = 0xb0b6f0, GetStringAllocator = 0x3dbe0;
constexpr std::int32_t Finished = 3, SteamFinished = 2, Closed = -1;
constexpr std::size_t MaxNameCharacters = 256;

// Exact production prefixes; tools/verify_native_hooks.py checks the same table.
struct Prefix { std::uintptr_t rva; std::array<std::uint8_t, 12> bytes; };
constexpr Prefix NameEntryPrefixes[]{
    {0xb0b410, {0x4c,0x8b,0x51,0x08,0x4d,0x85,0xd2,0x75,0x03,0x32,0xc0,0xc3}}, // SoftKey setup
    {0xb0b3b0, {0x40,0x53,0x48,0x83,0xec,0x20,0x48,0x8b,0xd9,0x8b,0x49,0x18}}, // SoftKey cancel
    {0xb0b4a0, {0x8b,0x51,0x18,0xff,0xca,0x74,0x27,0xff,0xca,0x75,0x2c,0x48}}, // SoftKey status
    {0xb0b590, {0x48,0x89,0x5c,0x24,0x20,0x55,0x57,0x41,0x56,0x48,0x83,0xec}}, // SoftKey text
    {0xb0b6f0, {0x40,0x55,0x57,0x41,0x57,0x48,0x83,0xec,0x60,0x45,0x33,0xff}}, // SoftKey open
    {0x3dbe0, {0x48,0x8b,0x05,0xc1,0x90,0x5d,0x01,0x48,0x85,0xc0,0x74,0x07}},  // string heap
    {0x833650, {0xb8,0x01,0x00,0x00,0x00,0xf0,0x0f,0xc1,0x01,0xc3,0xcc,0x5b}}, // retain
    {0x833690, {0x83,0xc8,0xff,0xf0,0x0f,0xc1,0x01,0xc3,0xcc,0x8c,0x23,0x2f}}, // unref
    {0x105b00, {0x40,0x53,0x48,0x83,0xec,0x20,0x48,0x8b,0x01,0x48,0x8b,0xd9}}, // CloseGroup
};
constexpr std::uintptr_t Retain = 0x833650, Unref = 0x833690;
constexpr std::uintptr_t CommandSelectJobVtable = 0x10aed78;  // FexCommandSelectJob
constexpr std::uintptr_t CommandSelectDialogVtable = 0x10ae118;  // FexCommandSelectDialog
constexpr std::uintptr_t CloseGroup = 0x105b00;
constexpr unsigned long long CloseTimeoutMs = 3000;

Result failure(const char* detail) { return Result::failure(Error::AdapterFailure, detail); }
bool copy(std::uintptr_t source, void* output, std::size_t length) {
    SIZE_T copied = 0;
    return source && output && ReadProcessMemory(GetCurrentProcess(),
        reinterpret_cast<const void*>(source), output, length, &copied) && copied == length;
}
template<class T> T& at(std::uintptr_t address) { return *reinterpret_cast<T*>(address); }

// Game wstring: +0 inline[8 wchar] or pointer, +10 size, +18 capacity (7 = SSO),
// +20 allocator (vtable+18 flags, bit5 = container heap; vtable+68 frees).
// SoftKey description objects extend it with flag@28 and int@30 (FF1B90).
using GameText = std::array<std::uint8_t, 0x40>;
bool container_heap(void* allocator) {
    if (!allocator) return false;
    std::uintptr_t vtable = 0, flags_function = 0;
    if (!copy(reinterpret_cast<std::uintptr_t>(allocator), &vtable, sizeof vtable) ||
        !copy(vtable + 0x18, &flags_function, sizeof flags_function) || !flags_function) return false;
    std::uint8_t scratch[16]{};
    using Flags = const std::uint32_t* (*)(void*, void*, std::uint64_t);
    const auto* flags = reinterpret_cast<Flags>(flags_function)(allocator, scratch, 0);
    return flags && ((*flags >> 5) & 1);
}
void init_text(GameText& text, void* heap) {
    std::memset(text.data(), 0, text.size());
    const auto address = reinterpret_cast<std::uintptr_t>(text.data());
    at<std::uint64_t>(address + 0x18) = 7;
    at<void*>(address + 0x20) = heap;
}
std::wstring read_text(const GameText& text) {
    const auto address = reinterpret_cast<std::uintptr_t>(text.data());
    const auto size = at<std::uint64_t>(address + 0x10), capacity = at<std::uint64_t>(address + 0x18);
    if (!size || size > MaxNameCharacters || capacity < size) return {};
    const auto* data = capacity >= 8 ? at<const wchar_t*>(address) : reinterpret_cast<const wchar_t*>(address);
    return data ? std::wstring(data, static_cast<std::size_t>(size)) : std::wstring{};
}
void free_text(GameText& text) {
    const auto address = reinterpret_cast<std::uintptr_t>(text.data());
    auto* allocator = at<void*>(address + 0x20);
    if (at<std::uint64_t>(address + 0x18) >= 8 && allocator) {
        auto* buffer = at<void*>(address);
        using Free = void (*)(void*, void*);
        const auto vtable = at<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(allocator));
        if (buffer) reinterpret_cast<Free>(at<std::uintptr_t>(vtable + 0x68))(allocator, buffer);
    }
    std::memset(text.data(), 0, text.size());
}
bool keys_down(std::initializer_list<int> keys) {
    for (const int key : keys) if (GetAsyncKeyState(key) & 0x8000) return true;
    return false;
}
} // namespace

bool NativeNameEntry::name_character(wchar_t c) {
    return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') || c == L' ' ||
           (c >= 0x0400 && c <= 0x045F) || c == 0x0490 || c == 0x0491;
}

bool NativeNameEntry::name_alphabet(const std::wstring& text) {
    for (const wchar_t c : text) if (!name_character(c)) return false;
    return true;
}

Result NativeNameEntry::verify() const {
    if (!base_ || GetCurrentThreadId() != thread_) return failure("Native name entry requires the verified game thread");
    for (const auto& prefix : NameEntryPrefixes) {
        std::array<std::uint8_t, 12> actual{};
        if (!copy(base_ + prefix.rva, actual.data(), actual.size()) || actual != prefix.bytes)
            return failure("Native name entry code differs from the verified executable");
    }
    return Result::success();
}

std::uintptr_t NativeNameEntry::manager() const {
    std::uintptr_t root = 0, holder = 0, manager = 0, vtable = 0;
    if (!copy(base_ + ManagerRoot, &root, sizeof root) || !copy(root + 0x60, &holder, sizeof holder) ||
        !copy(holder + 0x658, &manager, sizeof manager) || !copy(manager, &vtable, sizeof vtable) ||
        vtable != base_ + ManagerVtable) return 0;
    return manager;
}

Result NativeNameEntry::bind(std::uint32_t engine_thread_id) {
    if (thread_ && thread_ != engine_thread_id) return failure("Native name entry is bound to another thread");
    thread_ = engine_thread_id;
    return verify();
}

Result NativeNameEntry::begin(std::size_t page, const std::string& character) {
    auto result = verify(); if (!result) return result;
    if (stage_ == Stage::Editing) { result = cancel(); if (!result) return result; }
    stage_ = Stage::WaitRelease; page_ = page; character_ = character; text_.clear();
    released_at_ = done_at_ = keys_up_since_ = 0;
    input_blocked_.store(true, std::memory_order_release);
    return Result::success();
}

Result NativeNameEntry::open() {
    auto result = verify(); if (!result) return result;
    const auto m = manager(); if (!m) return failure("Native SoftKeyManager is unavailable");
    if (at<std::int32_t>(m + 0x18) != 0) return failure("Native SoftKeyManager is already in use");
    using GetHeap = void* (*)();
    auto* heap = reinterpret_cast<GetHeap>(base_ + GetStringAllocator)();
    if (!container_heap(heap)) return failure("Native string heap is unavailable");
    GameText description{}; init_text(description, heap);
    using SetupBox = bool (*)(std::uintptr_t, void*, const std::int32_t*, std::int32_t);
    const bool steam = reinterpret_cast<SetupBox>(base_ + Setup)(m, description.data(), Rect.data(), MaxLength);
    free_text(description);
    if (!steam) {
        // B0B410 stores the box geometry only beside a Steam keyboard object;
        // mirror exactly those manager fields for the native edit box.
        for (std::size_t i = 0; i < Rect.size(); ++i) at<std::int32_t>(m + 0x1c + 4 * i) = Rect[i];
        at<std::int32_t>(m + 0x2c) = MaxLength;
    }
    using OpenBox = bool (*)(std::uintptr_t);
    unicode_input_.store(true, std::memory_order_release);
    if (!reinterpret_cast<OpenBox>(base_ + Open)(m)) {
        unicode_input_.store(false, std::memory_order_release);
        return failure("Native edit box could not be opened");
    }
    return Result::success();
}

void NativeNameEntry::finish(std::wstring text) {
    unicode_input_.store(false, std::memory_order_release);
    text_ = std::move(text); stage_ = Stage::Done;
    done_at_ = GetTickCount64(); keys_up_since_ = 0;
}

Result NativeNameEntry::tick(bool& finished) {
    finished = false;
    if (stage_ == Stage::Idle || stage_ == Stage::Done) return Result::success();
    if (GetCurrentThreadId() != thread_) return failure("Native name entry requires the verified game thread");
    const auto now = GetTickCount64();
    if (stage_ == Stage::WaitRelease) {
        if (keys_down({VK_RETURN, VK_SPACE, int{'E'}, VK_LBUTTON})) { released_at_ = 0; return Result::success(); }
        if (!released_at_) released_at_ = now;
        if (now - released_at_ < ReleaseMs) return Result::success();
        auto result = open();
        if (!result) { finish({}); finished = true; return result; }
        stage_ = Stage::Editing;
        return Result::success();
    }
    const auto m = manager();
    if (!m) { finish({}); finished = true; return failure("Native SoftKeyManager disappeared during entry"); }
    using StatusBox = std::int32_t (*)(std::uintptr_t);
    const auto status = reinterpret_cast<StatusBox>(base_ + Status)(m);
    if (status == Closed) { finish({}); finished = true; return Result::success(); }
    if (status != Finished && status != SteamFinished) return Result::success();
    using GetHeap = void* (*)();
    auto* heap = reinterpret_cast<GetHeap>(base_ + GetStringAllocator)();
    if (!container_heap(heap)) return failure("Native string heap is unavailable");
    GameText output{}; init_text(output, heap);
    using ReadBox = bool (*)(std::uintptr_t, void*);
    reinterpret_cast<ReadBox>(base_ + GetText)(m, output.data());
    auto text = read_text(output);
    free_text(output);
    finish(std::move(text)); finished = true;
    return Result::success();
}

Result NativeNameEntry::cancel() {
    if (stage_ != Stage::Editing && stage_ != Stage::WaitRelease) return Result::success();
    if (GetCurrentThreadId() != thread_) return failure("Native name entry requires the verified game thread");
    if (stage_ == Stage::Editing) {
        const auto m = manager();
        if (m && at<std::int32_t>(m + 0x18) != 0) {  // B0B3B0 closes Steam or the edit box
            using CancelBox = void (*)(std::uintptr_t);
            reinterpret_cast<CancelBox>(base_ + Cancel)(m);
        }
    }
    finish({});
    return Result::success();
}

Result NativeNameEntry::track(Window window, const NativeJobReference& job) {
    auto result = verify(); if (!result) return result;
    std::uintptr_t vtable = 0;
    if (!job.pointer || !copy(job.pointer, &vtable, sizeof vtable) || vtable != base_ + CommandSelectJobVtable)
        return failure("Tracked build window is not a native FexCommandSelectJob");
    // job+28 is copied from builder+8 (the FE style) when 2B670 creates the job.
    std::uintptr_t owner = 0, owner_vtable = 0;
    if (!copy(job.pointer + 0x28, &owner, sizeof owner) || !owner ||
        !copy(owner, &owner_vtable, sizeof owner_vtable) || owner_vtable < base_)
        return failure("Tracked build window has no native owner");
    const auto slot = static_cast<std::size_t>(window);
    release(slot);
    using Increment = std::int32_t (*)(std::int32_t*);
    reinterpret_cast<Increment>(base_ + Retain)(reinterpret_cast<std::int32_t*>(job.pointer + 8));
    jobs_[slot] = job.pointer; owners_[slot] = owner; owner_vtables_[slot] = owner_vtable;
    return Result::success();
}

void NativeNameEntry::release(std::size_t slot) {
    if (slot >= jobs_.size() || !jobs_[slot]) return;
    const auto job = jobs_[slot], owner = owners_[slot], owner_vtable = owner_vtables_[slot];
    jobs_[slot] = owners_[slot] = owner_vtables_[slot] = 0;
    // The destructor 2AE20 calls job+28's detach (vtable+8) while job+20 holds
    // a dialog. Destroy only while that owner is still the tracked object.
    std::uintptr_t current_owner = 0, current_vtable = 0;
    const bool owner_alive = copy(job + 0x28, &current_owner, sizeof current_owner) &&
        current_owner == owner && copy(owner, &current_vtable, sizeof current_vtable) &&
        current_vtable == owner_vtable;
    using Decrement = std::int32_t (*)(std::int32_t*);
    if (reinterpret_cast<Decrement>(base_ + Unref)(reinterpret_cast<std::int32_t*>(job + 8)) == 1) {
        if (!owner_alive) { ++abandoned_; return; }
        using Destroy = void (*)(void*);
        reinterpret_cast<Destroy>(at<std::uintptr_t>(at<std::uintptr_t>(job)))(reinterpret_cast<void*>(job));
    }
}

void NativeNameEntry::release_finished() {
    if (!thread_ || GetCurrentThreadId() != thread_) return;
    for (std::size_t slot = 0; slot < jobs_.size(); ++slot) {
        if (!jobs_[slot]) continue;
        std::int32_t state = 0;
        if (copy(jobs_[slot] + 0x10, &state, sizeof state) && (state == 2 || state == 3)) release(slot);
    }
}

bool NativeNameEntry::suspends(const void* dialog) const {
    // job+20 is the dialog created on the job's first run (2C590); our
    // reference keeps the job readable. Only pointer equality is used.
    const auto job = jobs_[static_cast<std::size_t>(Window::Name)];
    return dialog && job && input_blocked() && GetCurrentThreadId() == thread_ &&
           at<std::uintptr_t>(job + 0x20) == reinterpret_cast<std::uintptr_t>(dialog);
}

void NativeNameEntry::close_windows(bool all) {
    closing_order_ = {static_cast<std::size_t>(Window::Name), static_cast<std::size_t>(Window::Page),
                      static_cast<std::size_t>(Window::List)};
    closing_ = 0; closing_end_ = all ? 3 : 1; close_called_ = false; close_called_at_ = 0;
}

Result NativeNameEntry::step_closing() {
    if (closing_ >= closing_end_) return Result::success();
    if (GetCurrentThreadId() != thread_) return failure("Native name entry requires the verified game thread");
    const auto slot = closing_order_[closing_];
    const auto job = jobs_[slot];
    const auto next = [this, slot] { release(slot); ++closing_; close_called_ = false; close_called_at_ = 0; };
    if (!job) { ++closing_; close_called_ = false; return Result::success(); }
    const auto state = at<std::int32_t>(job + 0x10);
    if (state == 2 || state == 3) { next(); return Result::success(); }  // window already gone
    const auto dialog = at<std::uintptr_t>(job + 0x20);
    if (!dialog) return Result::success();                              // not created yet
    std::uintptr_t vtable = 0;
    if (!copy(dialog, &vtable, sizeof vtable) || vtable != base_ + CommandSelectDialogVtable) {
        closing_ = closing_end_; return failure("Build window to close is not a native FexCommandSelectDialog");
    }
    const auto now = GetTickCount64();
    if (!close_called_) {
        // +1E is the group's "active" flag: CloseGroup clears it (and activates
        // the parent through 1060B0); the job finishes once it reads zero.
        if (at<std::uint8_t>(dialog + 0x1e)) {
            using Close = void (*)(std::uintptr_t);
            reinterpret_cast<Close>(base_ + CloseGroup)(dialog);
        }
        close_called_ = true; close_called_at_ = now;
        return Result::success();
    }
    if (now - close_called_at_ > CloseTimeoutMs) {
        closing_ = closing_end_; return failure("Native build window did not finish after CloseGroup");
    }
    return Result::success();
}

bool NativeNameEntry::update_input_block() {
    if (!input_blocked()) return false;
    if (stage_ == Stage::WaitRelease || stage_ == Stage::Editing) return false;
    const auto now = GetTickCount64();
    if (!done_at_) done_at_ = now;
    bool held = false;
    for (int key = 0x01; key <= 0xfe && !held; ++key) held = (GetAsyncKeyState(key) & 0x8000) != 0;
    if (held) keys_up_since_ = 0;
    else if (!keys_up_since_) keys_up_since_ = now;
    const bool drained = keys_up_since_ && now - keys_up_since_ >= DrainMs;
    if (!drained && now - done_at_ < DrainLimitMs) return false;
    input_blocked_.store(false, std::memory_order_release);
    return true;
}

} // namespace ds2build::native
