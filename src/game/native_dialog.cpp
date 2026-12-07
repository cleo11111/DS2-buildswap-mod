#include "native_dialog.hpp"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <array>
#include <cstddef>
#include <cstring>
#include <utility>

namespace ds2build::native {
namespace {
constexpr std::uintptr_t ImageSize = 30892032;
constexpr std::uintptr_t MemberJobVtable = 0x10ba690;
constexpr std::size_t BuilderSize = 0x8c0;
constexpr std::uintptr_t BuilderCount = 0x840;
constexpr std::uintptr_t CommandVtable = 0x10aecc8;

bool copy(std::uintptr_t source, void* output, std::size_t length) {
    SIZE_T copied = 0;
    return source && output && ReadProcessMemory(GetCurrentProcess(),
        reinterpret_cast<const void*>(source), output, length, &copied) && copied == length;
}
template<class T> bool read(std::uintptr_t source, T& output) {
    return copy(source, &output, sizeof output);
}
Result failure(const char* detail) { return Result::failure(Error::AdapterFailure, detail); }
bool valid_text(const std::wstring& text) {
    return !text.empty() && text.size() <= 4096 && text.find(L'\0') == std::wstring::npos;
}

// Prefix is exactly the native member functor consumed by D1840/D1860. The
// remaining plain fields are borrowed module-owned context; native release
// 2D1D0 retrieves the allocation's allocator and frees its complete block.
struct EntryJob {
    std::uintptr_t vtable;
    std::int32_t references;
    std::uint32_t padding;
    std::uintptr_t member_function;
    std::int64_t adjustment;
    std::uintptr_t native_context;
    NativeDialogHandler handler;
    BonfireEntryHandler bonfire_handler;
    std::uintptr_t context;
    void* user_data;
    std::uint32_t engine_thread;
    std::uint32_t reserved;
};
static_assert(offsetof(EntryJob, member_function) == 0x10);
static_assert(offsetof(EntryJob, native_context) == 0x20);
static_assert(sizeof(EntryJob) == 0x50);

NativeJobReference* invoke(EntryJob* job, NativeJobReference* out) {
    if (!out) return nullptr;
    out->pointer = 0;
    if (!job || GetCurrentThreadId() != job->engine_thread) return out;
    // Native D1860 dereferences the returned reference container even when its
    // pointer is empty. Always return its supplied container, including errors.
    if (job->handler) job->handler(reinterpret_cast<void*>(job->context), out);
    else if (job->bonfire_handler) job->bonfire_handler(job->context, out, job->user_data);
    return out;
}

Result allocate_entry(std::uintptr_t base, std::uint32_t thread,
                      NativeDialogHandler handler, BonfireEntryHandler bonfire_handler,
                      std::uintptr_t context, void* user_data, NativeJobReference& out) {
    if (out.pointer || (!handler && !bonfire_handler)) return failure("Native UI entry callback is invalid");
    using GetAllocator = void* (*)();
    using Allocate = void* (*)(std::size_t, std::size_t, void*);
    auto* allocator = reinterpret_cast<GetAllocator>(base + 0x46bd0)();
    if (!allocator) return failure("Native UI allocation service is unavailable");
    auto* job = static_cast<EntryJob*>(
        reinterpret_cast<Allocate>(base + 0x833320)(sizeof(EntryJob), 8, allocator));
    if (!job) return failure("Native UI callback could not be allocated");
    *job = {base + MemberJobVtable, 1, 0, reinterpret_cast<std::uintptr_t>(&invoke),
            0, reinterpret_cast<std::uintptr_t>(job), handler, bonfire_handler,
            context, user_data, thread, 0};
    out.pointer = reinterpret_cast<std::uintptr_t>(job);
    return Result::success();
}
} // namespace

Result NativeCommandDialog::bind(std::uint32_t engine_thread_id) {
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    std::array<std::uintptr_t, 3> methods{};
    if (!base_ || !engine_thread_id || !read(base_, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew <= 0 || dos.e_lfanew > 0x1000 ||
        !read(base_ + static_cast<std::uintptr_t>(dos.e_lfanew), nt) ||
        nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt.FileHeader.TimeDateStamp != 1663233821u || nt.OptionalHeader.SizeOfImage != ImageSize ||
        !read(base_ + MemberJobVtable, methods) || methods[0] != base_ + 0x2d1d0 ||
        methods[1] != base_ + 0xd17b0 || methods[2] != base_ + 0xd1840)
        return Result::failure(Error::VersionMismatch, "Native command-dialog executable profile differs");
    if (thread_ && thread_ != engine_thread_id)
        return failure("Native command dialogs were already bound to another engine thread");
    thread_ = engine_thread_id;
    return Result::success();
}

Result NativeCommandDialog::access() const {
    if (!base_ || !thread_) return failure("Native command dialogs are not bound");
    if (GetCurrentThreadId() != thread_) return failure("Native command dialogs require the observed game thread");
    return Result::success();
}

Result NativeCommandDialog::style_profile(std::uintptr_t style) const {
    std::uintptr_t vtable = 0, contents = 0;
    if (!read(style, vtable) || vtable < base_ || vtable >= base_ + ImageSize ||
        !read(vtable + 0x10, contents) || contents < base_ || contents >= base_ + ImageSize)
        return failure("Native command-dialog style is not the observed original FE provider");
    return Result::success();
}

Result NativeCommandDialog::builder_profile(std::uintptr_t builder, std::uint64_t& count) const {
    auto result = access(); if (!result) return result;
    std::uintptr_t style = 0;
    if (!read(builder + 8, style) || !read(builder + BuilderCount, count) || count >= 32)
        return failure("Native command-dialog builder or row count is invalid");
    return style_profile(style);
}

const wchar_t* NativeCommandDialog::retain(const std::wstring& caption) {
    return captions_.insert(caption).first->c_str();
}

Result NativeCommandDialog::make_entry_job(NativeDialogHandler handler, void* context,
                                          NativeJobReference& out) const {
    auto result = access(); if (!result) return result;
    return allocate_entry(base_, thread_, handler, nullptr,
                          reinterpret_cast<std::uintptr_t>(context), nullptr, out);
}

Result NativeCommandDialog::release(NativeJobReference& reference) const {
    auto result = access(); if (!result) return result;
    if (!reference.pointer) return Result::success();
    std::uintptr_t vtable = 0, release_function = 0;
    std::int32_t references = 0;
    if (!read(reference.pointer, vtable) || vtable < base_ || vtable >= base_ + ImageSize ||
        !read(vtable, release_function) || release_function < base_ || release_function >= base_ + ImageSize ||
        !read(reference.pointer + 8, references) || references < 1)
        return failure("Native UI job reference has an invalid ownership header");
    const auto pointer = reference.pointer;
    reference.pointer = 0;
    using Decrement = std::int32_t (*)(std::int32_t*);
    const auto previous = reinterpret_cast<Decrement>(base_ + 0x833690)(
        reinterpret_cast<std::int32_t*>(pointer + 8));
    if (previous == 1) {
        using Release = void (*)(void*);
        reinterpret_cast<Release>(release_function)(reinterpret_cast<void*>(pointer));
    } else if (previous < 1) return failure("Native UI reference count was not positive");
    return Result::success();
}

Result NativeCommandDialog::append_owned_job(void* native_builder, const std::wstring& caption,
                                            NativeJobReference& reference) {
    const auto builder = reinterpret_cast<std::uintptr_t>(native_builder);
    std::uint64_t before_count = 0;
    auto result = builder_profile(builder, before_count);
    if (!result || !valid_text(caption)) {
        release(reference);
        return result ? failure("Native command caption is empty or exceeds its text limit") : result;
    }
    const wchar_t* retained = nullptr;
    try { retained = retain(caption); }
    catch (...) { release(reference); return failure("Native command caption could not be retained"); }
    using Add = void* (*)(void*, const wchar_t*, NativeJobReference*);
    // 2B240 consumes the owned input reference. It retains one in the command
    // at +60, drops the input and zeroes the supplied reference container.
    reinterpret_cast<Add>(base_ + 0x2b240)(native_builder, retained, &reference);
    std::uint64_t after_count = 0;
    std::uintptr_t row = 0, vtable = 0, row_caption = 0;
    if (!read(builder + BuilderCount, after_count) || after_count != before_count + 1 ||
        !read(builder + 0x38 + before_count * 8, row) || !row ||
        !read(row, vtable) || vtable != base_ + CommandVtable ||
        !read(row + 0x10, row_caption) || row_caption != reinterpret_cast<std::uintptr_t>(retained) ||
        reference.pointer)
        return failure("Native command builder did not retain the additional action row");
    return Result::success();
}

Result NativeCommandDialog::append(void* builder, const std::wstring& caption,
                                  NativeDialogHandler handler, void* context) {
    std::uint64_t count = 0;
    auto result = builder_profile(reinterpret_cast<std::uintptr_t>(builder), count);
    if (!result) return result;
    if (!valid_text(caption) || !handler) return failure("Native command action is invalid");
    NativeJobReference reference{};
    result = make_entry_job(handler, context, reference); if (!result) return result;
    return append_owned_job(builder, caption, reference);
}

Result NativeCommandDialog::append(void* builder, const std::wstring& caption,
                                  BonfireEntryHandler handler, std::uintptr_t context, void* user_data) {
    std::uint64_t count = 0;
    auto result = builder_profile(reinterpret_cast<std::uintptr_t>(builder), count);
    if (!result) return result;
    if (!valid_text(caption) || !handler) return failure("Native bonfire action is invalid");
    NativeJobReference reference{};
    result = allocate_entry(base_, thread_, nullptr, handler, context, user_data, reference);
    if (!result) return result;
    return append_owned_job(builder, caption, reference);
}

Result NativeCommandDialog::create(std::uintptr_t style, const NativeDialogConfig& config,
                                  const std::wstring& title, const NativeDialogChoice* choices,
                                  std::size_t count, NativeJobReference& out) {
    auto result = access(); if (!result) return result;
    if (out.pointer || !choices || !count || count > 32 || !valid_text(title) ||
        config.selected < 0 || std::size_t(config.selected) >= count ||
        config.visible_rows < 1 || config.visible_rows > 256)
        return failure("Native command-dialog choices, title or config are invalid");
    for (std::size_t i = 0; i < count; ++i)
        if (!choices[i].handler || !valid_text(choices[i].caption))
            return failure("Native command-dialog choice is invalid");
    result = style_profile(style); if (!result) return result;
    const wchar_t* retained_title = nullptr;
    try { retained_title = retain(title); }
    catch (...) { return failure("Native command-dialog title could not be retained"); }
    alignas(8) std::array<std::byte, BuilderSize> builder{};
    using Construct = void* (*)(void*, void*, const NativeDialogConfig*);
    using Title = void* (*)(void*, const wchar_t*);
    using Start = void* (*)(void*);
    using Finish = NativeJobReference* (*)(void*, NativeJobReference*);
    using Destroy = void (*)(void*);
    reinterpret_cast<Construct>(base_ + 0x2aad0)(builder.data(), reinterpret_cast<void*>(style), &config);
    reinterpret_cast<Title>(base_ + 0x2c580)(builder.data(), retained_title);
    reinterpret_cast<Start>(base_ + 0x2b170)(builder.data());
    for (std::size_t i = 0; i < count; ++i) {
        result = append(builder.data(), choices[i].caption, choices[i].handler, choices[i].context);
        if (!result) break;
    }
    if (result) {
        reinterpret_cast<Finish>(base_ + 0x2b670)(builder.data(), &out);
        std::uintptr_t vtable = 0;
        if (!out.pointer || !read(out.pointer, vtable) || vtable != base_ + 0x10aed78)
            result = failure("Native command-dialog finish did not return its original FE job");
    }
    // The production D6DC0 builder cleans up its data at this exact +10 offset
    // after finish; the returned dialog job has its own retained row references.
    reinterpret_cast<Destroy>(base_ + 0x2aed0)(builder.data() + 0x10);
    if (!result && out.pointer) release(out);
    return result;
}

Result NativeCommandDialog::create_from_builder(void* original_builder, const std::wstring& title,
                                               const NativeDialogChoice* choices, std::size_t count,
                                               NativeJobReference& out) {
    const auto builder = reinterpret_cast<std::uintptr_t>(original_builder);
    std::uint64_t rows = 0;
    auto result = builder_profile(builder, rows); if (!result) return result;
    std::uintptr_t style = 0;
    NativeDialogConfig config{};
    if (!read(builder + 8, style) || !read(builder + 0x8a0, config))
        return failure("Original command-dialog style/config could not be read");
    config.selected = 0;
    return create(style, config, title, choices, count, out);
}

Result append_native_command(void* builder, const wchar_t* caption,
                             BonfireEntryHandler handler, std::uintptr_t context,
                             void* user_data, std::uint32_t engine_thread_id) {
    static NativeCommandDialog commands(reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)));
    auto result = commands.bind(engine_thread_id); if (!result) return result;
    if (!caption) return failure("Additional native command caption is missing");
    return commands.append(builder, caption, handler, context, user_data);
}

} // namespace ds2build::native
