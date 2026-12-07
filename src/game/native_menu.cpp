#include "native_menu.hpp"
#include "native_adapter.hpp"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstring>

namespace ds2build::native {
namespace {
constexpr std::uintptr_t RecordVtable = 0x10adca8;
constexpr std::uintptr_t MemberJobVtable = 0x10ba690;
constexpr std::uintptr_t AppendRecord = 0xd2a40;
constexpr std::uintptr_t GetAllocator = 0x46bd0;
constexpr std::uintptr_t Allocate = 0x833320;
constexpr std::uintptr_t DecrementReference = 0x833690;
constexpr std::size_t RecordSize = 0x90;

bool read(std::uintptr_t address, void* destination, std::size_t size) {
    SIZE_T got = 0;
    return address && destination && ReadProcessMemory(GetCurrentProcess(),
        reinterpret_cast<void*>(address), destination, size, &got) && got == size;
}
template<class T> T at(std::uintptr_t address) {
    T value{}; read(address, &value, sizeof(value)); return value;
}
Result fail(const char* reason) {
    return Result::failure(Error::AdapterFailure, reason);
}
struct NativeActionVector {
    std::uintptr_t begin, end, capacity, allocator;
};
// The first0x28 bytes match the native generic member functor. The extra fields
// are opaque callback context. Native release retrieves the allocation's own
// allocator then frees the whole allocation; it does not assume its byte size.
struct EntryJob {
    std::uintptr_t vtable;
    std::int32_t references;
    std::uint32_t padding;
    std::uintptr_t member_function;
    std::int64_t this_adjustment;
    std::uintptr_t context;
    std::uintptr_t top;
    BonfireEntryHandler handler;
    void* user_data;
};
static_assert(sizeof(EntryJob) == 0x40);
static_assert(offsetof(EntryJob, member_function) == 0x10);
static_assert(offsetof(EntryJob, context) == 0x20);

NativeJobReference* invoke_entry(EntryJob* job, NativeJobReference* out) {
    if (!out) return nullptr;
    out->pointer = 0;
    if (job && job->handler) job->handler(job->top, out, job->user_data);
    return out;
}
void set_path(std::byte* record, std::size_t offset,
              const NativeComponentPath& path) {
    // Native fixed ID array:8 dwords plus unused padding, count at+28.
    std::memset(record + offset, 0, 0x30);
    std::memcpy(record + offset, path.ids.data(), path.count * sizeof(std::uint32_t));
    const std::uint64_t count = path.count;
    std::memcpy(record + offset + 0x28, &count, sizeof(count));
}
}

Result NativeBonfireMenu::append(std::uintptr_t top, void* native_vector,
    const BonfireEntry& entry, bool widgets_verified, std::uint32_t engine_thread) {
    if (!base_ || !engine_thread || engine_thread != GetCurrentThreadId())
        return fail("Native bonfire entries require the verified engine thread");
    if (!widgets_verified || !entry.handler || !entry.button_path.count ||
        entry.button_path.count > 8 || !entry.description_path.count ||
        entry.description_path.count > 8)
        return fail("The additional native bonfire row widgets are not verified");
    if (at<std::uintptr_t>(top) != base_ + Profile::BonfireVtable ||
        at<std::uintptr_t>(top + 0x68) != top)
        return fail("Native bonfire group profile does not match");
    NativeActionVector vector{};
    if (!read(reinterpret_cast<std::uintptr_t>(native_vector), &vector, sizeof(vector)) ||
        !vector.begin || vector.end < vector.begin || vector.capacity < vector.end ||
        !vector.allocator || (vector.end-vector.begin) % RecordSize ||
        (vector.end-vector.begin)/RecordSize < 1 || (vector.end-vector.begin)/RecordSize >= 32)
        return fail("Native bonfire action vector is invalid");
    // Refuse duplicate insertion if another builder pass already augmented it.
    for (auto p = vector.begin; p != vector.end; p += RecordSize) {
        if (at<std::uintptr_t>(p) != base_ + RecordVtable)
            return fail("Native bonfire action record type differs");
        if (at<std::uint32_t>(p+0x70) == 11 &&
            at<std::uint32_t>(p+0x74) == entry.caption_id) return Result::success();
    }
    alignas(8) std::array<std::byte, RecordSize> record{};
    if (!read(vector.end-RecordSize, record.data(), record.size()))
        return fail("Native bonfire row prototype could not be read");
    const auto prototype_job = at<std::uintptr_t>(vector.end-RecordSize+0x88);
    if (!prototype_job || at<std::uintptr_t>(prototype_job) != base_ + MemberJobVtable)
        return fail("Native bonfire callback prototype differs");
    // Verified untouched entry prefixes. The external loader additionally
    // checks the complete EXE hash before this UI helper is reachable.
    const unsigned char append_prefix[]{0x48,0x89,0x5c,0x24,0x08,0x57,0x48,0x83,0xec,0x20};
    unsigned char actual[sizeof(append_prefix)]{};
    if (!read(base_+AppendRecord, actual, sizeof(actual)) ||
        std::memcmp(actual, append_prefix, sizeof(actual)))
        return fail("Native bonfire append function was changed by another hook");

    using AllocatorFunction = void* (*)();
    using AllocateFunction = void* (*)(std::size_t, std::size_t, void*);
    const auto allocator = reinterpret_cast<AllocatorFunction>(base_+GetAllocator)();
    if (!allocator) return fail("Native UI allocator is unavailable");
    auto* job = static_cast<EntryJob*>(
        reinterpret_cast<AllocateFunction>(base_+Allocate)(sizeof(EntryJob),8,allocator));
    if (!job) return fail("Native bonfire callback allocation failed");
    *job = {base_+MemberJobVtable,1,0,reinterpret_cast<std::uintptr_t>(&invoke_entry),
            0,reinterpret_cast<std::uintptr_t>(job),top,entry.handler,entry.user_data};
    set_path(record.data(), 8, entry.button_path);
    set_path(record.data(), 0x38, entry.description_path);
    const std::uint32_t category = 11;
    std::memcpy(record.data()+0x70,&category,4);
    std::memcpy(record.data()+0x74,&entry.caption_id,4);
    std::memcpy(record.data()+0x78,&category,4);
    std::memcpy(record.data()+0x7c,&entry.description_id,4);
    const auto job_pointer = reinterpret_cast<std::uintptr_t>(job);
    std::memcpy(record.data()+0x88,&job_pointer,sizeof(job_pointer));
    using AppendFunction = void (*)(void*, const void*);
    reinterpret_cast<AppendFunction>(base_+AppendRecord)(native_vector,record.data());
    // D1710 native copy retained the new job. Drop only our temporary owner.
    // Native D2090 and later dispatch cleanup own the vector's reference.
    using DecrementFunction = int (*)(std::int32_t*);
    const auto previous = reinterpret_cast<DecrementFunction>(base_+DecrementReference)(&job->references);
    if (previous == 1) {
        using ReleaseFunction = void (*)(void*);
        const auto release = at<std::uintptr_t>(job->vtable);
        reinterpret_cast<ReleaseFunction>(release)(job);
    }
    NativeActionVector after{};
    if (!read(reinterpret_cast<std::uintptr_t>(native_vector),&after,sizeof(after)) ||
        (after.end-after.begin)/RecordSize != (vector.end-vector.begin)/RecordSize+1)
        return fail("Native bonfire append did not produce one additional row");
    return Result::success();
}

const wchar_t* NativeBonfireMenu::text(std::int32_t category, std::int32_t id) {
    if (category != 11) return nullptr;
    if (id == 0x7f000001) return L"Наборы";
    if (id == 0x7f000002) return L"Настройка пяти наборов экипировки и покупка уровней.";
    return nullptr;
}
} // namespace ds2build::native
