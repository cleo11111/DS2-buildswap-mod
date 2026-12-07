#include "native_diagnostics.hpp"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <MinHook.h>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>

namespace ds2build::native {
namespace {
constexpr std::uintptr_t AssertBackendRva = 0x832ce0;
constexpr std::uintptr_t GameImageSize = 30892032;
constexpr unsigned char AssertPrefix[] = {0xe9, 0xe6, 0x6e, 0x42, 0x01};
constexpr std::size_t StringLimit = 512;
constexpr USHORT FrameLimit = 24;
static_assert(sizeof(void*) == 8, "The native assertion ABI is Windows x64.");

// 0x832CB0 is variadic. Its wrapper passes a borrowed va_list pointer in R9
// to this fixed backend. The return type is not proven void, so forward RAX.
using AssertBackend = std::uintptr_t (*)(const char*, std::uint32_t,
                                         const char*, void*);
AssertBackend original_assert = nullptr;
std::uintptr_t game_base = 0;
std::wstring log_path;
std::wstring crash_path;
void* exception_handler = nullptr;
bool installed = false;
thread_local bool writing_log = false;
SRWLOCK install_lock = SRWLOCK_INIT;
volatile LONG writing_exception = 0;
// No heap allocation or large new stack frame in the VEH. Concurrent or
// recursive exceptions skip telemetry and retain their original handling.
char exception_buffer[32768]{};

struct InstallLock {
    InstallLock() { AcquireSRWLockExclusive(&install_lock); }
    ~InstallLock() { ReleaseSRWLockExclusive(&install_lock); }
};

bool copy(std::uintptr_t address, void* output, std::size_t length) noexcept {
    SIZE_T read = 0;
    return address && ReadProcessMemory(GetCurrentProcess(),
        reinterpret_cast<const void*>(address), output, length, &read) &&
        read == length;
}

struct Record {
    char* bytes;
    std::size_t capacity;
    std::size_t used = 0;

    Record(char* buffer, std::size_t length) : bytes(buffer), capacity(length) {
        bytes[0] = '\0';
    }

    void character(char value) noexcept {
        if (used + 1 < capacity) {
            bytes[used++] = value;
            bytes[used] = '\0';
        }
    }
    void literal(const char* text) noexcept {
        while (*text) character(*text++);
    }
    template<class... Args>
    void format(const char* controlled_format, Args... args) noexcept {
        const auto available = capacity - used;
        const int length = std::snprintf(bytes + used, available,
                                         controlled_format, args...);
        if (length < 0) return;
        used += static_cast<std::size_t>(length) < available
            ? static_cast<std::size_t>(length) : available - 1;
    }
    void ascii(const char* source) noexcept {
        // Read one byte at a time to avoid crossing into an unreadable page
        // beyond an otherwise valid NUL-terminated string.
        character('"');
        if (!source) {
            literal("<null>");
        } else {
            const auto address = reinterpret_cast<std::uintptr_t>(source);
            bool finished = false;
            for (std::size_t i = 0; i < StringLimit; ++i) {
                unsigned char value = 0;
                if (address > std::numeric_limits<std::uintptr_t>::max() - i ||
                    !copy(address + i, &value, sizeof(value))) {
                    literal("<unreadable>");
                    finished = true;
                    break;
                }
                if (!value) {
                    finished = true;
                    break;
                }
                if (value == '"' || value == '\\') {
                    character('\\');
                    character(static_cast<char>(value));
                } else if (value >= 0x20 && value <= 0x7e) {
                    character(static_cast<char>(value));
                } else {
                    format("\\x%02x", static_cast<unsigned>(value));
                }
            }
            if (!finished) literal("<truncated>");
        }
        character('"');
    }
};

void append_record(const std::wstring& path, const Record& record) noexcept {
    const HANDLE handle = CreateFileW(path.c_str(), FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(handle, record.bytes, static_cast<DWORD>(record.used), &written, nullptr);
    CloseHandle(handle);
}

void timestamp(Record& record) noexcept {
    SYSTEMTIME time{};
    GetLocalTime(&time);
    record.format("[%04u-%02u-%02u %02u:%02u:%02u.%03u] pid=%lu tid=%lu\r\n",
        static_cast<unsigned>(time.wYear), static_cast<unsigned>(time.wMonth),
        static_cast<unsigned>(time.wDay), static_cast<unsigned>(time.wHour),
        static_cast<unsigned>(time.wMinute), static_cast<unsigned>(time.wSecond),
        static_cast<unsigned>(time.wMilliseconds),
        static_cast<unsigned long>(GetCurrentProcessId()),
        static_cast<unsigned long>(GetCurrentThreadId()));
}

void mapped_address(Record& record, const char* label, std::uintptr_t address) noexcept {
    record.format("%s=0x%llx", label, static_cast<unsigned long long>(address));
    MEMORY_BASIC_INFORMATION region{};
    if (!address || !VirtualQuery(reinterpret_cast<const void*>(address),
                                  &region, sizeof(region))) {
        record.literal(" <unmapped>\r\n");
        return;
    }
    const auto allocation = reinterpret_cast<std::uintptr_t>(region.AllocationBase);
    record.format(" allocation=0x%llx+0x%llx region=0x%llx size=0x%llx state=0x%lx protect=0x%lx type=0x%lx",
        static_cast<unsigned long long>(allocation),
        static_cast<unsigned long long>(address - allocation),
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(region.BaseAddress)),
        static_cast<unsigned long long>(region.RegionSize),
        static_cast<unsigned long>(region.State), static_cast<unsigned long>(region.Protect),
        static_cast<unsigned long>(region.Type));
    if (address >= game_base && address - game_base < GameImageSize)
        record.format(" game+0x%llx", static_cast<unsigned long long>(address - game_base));
    // Symbolize allocation bases offline. Module-name APIs may acquire the
    // loader lock on this faulting thread while it holds other native locks.
    record.literal("\r\n");
}

bool executable_address(std::uintptr_t address) noexcept {
    MEMORY_BASIC_INFORMATION region{};
    if (!address || !VirtualQuery(reinterpret_cast<const void*>(address), &region, sizeof(region)) ||
        region.State != MEM_COMMIT || (region.Protect & PAGE_GUARD)) return false;
    const DWORD protect = region.Protect & 0xff;
    return protect == PAGE_EXECUTE || protect == PAGE_EXECUTE_READ ||
        protect == PAGE_EXECUTE_READWRITE || protect == PAGE_EXECUTE_WRITECOPY;
}

void memory_bytes(Record& record, const char* label, std::uintptr_t start,
                  std::size_t length) noexcept {
    record.format("%s (bounded RPM):", label);
    for (std::size_t i = 0; i < length; ++i) {
        if (i % 16 == 0)
            record.format("\r\n 0x%llx:", static_cast<unsigned long long>(start + i));
        unsigned char byte = 0;
        if (start <= std::numeric_limits<std::uintptr_t>::max() - i &&
            copy(start + i, &byte, sizeof(byte)))
            record.format(" %02x", static_cast<unsigned>(byte));
        else record.literal(" ??");
    }
    record.literal("\r\n");
}

void pointer_head(Record& record, const char* label, std::uintptr_t address) noexcept {
    // A register may contain an object, vtable, code pointer or ordinary scalar.
    // These are observations only: do not interpret one as a native object.
    record.format("%s_head@0x%llx:", label, static_cast<unsigned long long>(address));
    std::uintptr_t head[4]{};
    bool readable[4]{};
    for (std::size_t i = 0; i < 4; ++i) {
        readable[i] = address <= std::numeric_limits<std::uintptr_t>::max() - i * sizeof(std::uintptr_t) &&
            copy(address + i * sizeof(std::uintptr_t), &head[i], sizeof(head[i]));
        if (readable[i]) record.format(" +%02x=0x%llx", static_cast<unsigned>(i * sizeof(std::uintptr_t)),
                                      static_cast<unsigned long long>(head[i]));
        else record.format(" +%02x=<unreadable>", static_cast<unsigned>(i * sizeof(std::uintptr_t)));
    }
    record.literal("\r\n");
    if (!readable[0] || !head[0]) return;
    mapped_address(record, " first_pointer", head[0]);
    // Two more bounded dereferences expose a possible vtable's first entries.
    // Read-only and useful even when the pointer is corrupt or non-executable.
    for (std::size_t i = 0; i < 2; ++i) {
        std::uintptr_t next = 0;
        if (head[0] <= std::numeric_limits<std::uintptr_t>::max() - i * sizeof(next) &&
            copy(head[0] + i * sizeof(next), &next, sizeof(next))) {
            record.format(" possible_table[%u] ", static_cast<unsigned>(i));
            mapped_address(record, "target", next);
        }
    }
}

void stack_frames(Record& record) noexcept {
    void* frames[FrameLimit]{};
    const USHORT count = CaptureStackBackTrace(1, FrameLimit, frames, nullptr);
    record.format("Captured observer stack (%u frames; original fault stack is scanned separately):\r\n",
                  static_cast<unsigned>(count));
    for (USHORT i = 0; i < count; ++i) {
        record.format(" frame[%u] ", static_cast<unsigned>(i));
        mapped_address(record, "address", reinterpret_cast<std::uintptr_t>(frames[i]));
    }
}

void fault_stack(Record& record, std::uintptr_t stack) noexcept {
    constexpr std::size_t Slots = 128;
    constexpr std::size_t Candidates = 24;
    std::uintptr_t returns[Candidates]{};
    std::size_t offsets[Candidates]{};
    std::size_t found = 0, read_slots = 0;
    record.format("Fault RSP raw words (first 16 of at most %u scanned slots):\r\n", static_cast<unsigned>(Slots));
    for (std::size_t i = 0; i < Slots; ++i) {
        std::uintptr_t value = 0;
        const auto offset = i * sizeof(value);
        if (stack > std::numeric_limits<std::uintptr_t>::max() - offset ||
            !copy(stack + offset, &value, sizeof(value))) break;
        ++read_slots;
        if (i < 16) record.format(" rsp+0x%03x=0x%llx\r\n", static_cast<unsigned>(offset),
                                 static_cast<unsigned long long>(value));
        if (found < Candidates && executable_address(value)) {
            returns[found] = value;
            offsets[found++] = offset;
        }
    }
    record.format("Raw stack executable-pointer candidates: scanned=%u candidates=%u (not an unwound trace)\r\n",
                  static_cast<unsigned>(read_slots), static_cast<unsigned>(found));
    for (std::size_t i = 0; i < found; ++i) {
        record.format(" rsp+0x%03x ", static_cast<unsigned>(offsets[i]));
        mapped_address(record, "candidate", returns[i]);
    }
}

LONG CALLBACK observe_exception(EXCEPTION_POINTERS* exception) noexcept {
    if (!exception || !exception->ExceptionRecord || !exception->ContextRecord)
        return EXCEPTION_CONTINUE_SEARCH;
    const auto& fault = *exception->ExceptionRecord;
    // First-chance observation cannot determine whether a later native
    // handler will handle the fault. Avoid ordinary C++/debug exceptions.
    if (fault.ExceptionCode != EXCEPTION_ACCESS_VIOLATION &&
        fault.ExceptionCode != EXCEPTION_IN_PAGE_ERROR &&
        fault.ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION &&
        fault.ExceptionCode != EXCEPTION_INT_DIVIDE_BY_ZERO)
        return EXCEPTION_CONTINUE_SEARCH;
    if (InterlockedCompareExchange(&writing_exception, 1, 0) != 0)
        return EXCEPTION_CONTINUE_SEARCH;
    const DWORD previous_error = GetLastError();
    Record record(exception_buffer, sizeof(exception_buffer));
    timestamp(record);
    record.format("FIRST-CHANCE exception=0x%08lx flags=0x%08lx parameters=%lu (CONTINUE_SEARCH)\r\n",
        static_cast<unsigned long>(fault.ExceptionCode), static_cast<unsigned long>(fault.ExceptionFlags),
        static_cast<unsigned long>(fault.NumberParameters));
    const auto& context = *exception->ContextRecord;
    mapped_address(record, "exception_address", reinterpret_cast<std::uintptr_t>(fault.ExceptionAddress));
    mapped_address(record, "RIP", context.Rip);
    if ((fault.ExceptionCode == EXCEPTION_ACCESS_VIOLATION || fault.ExceptionCode == EXCEPTION_IN_PAGE_ERROR) &&
        fault.NumberParameters >= 2) {
        const auto type = fault.ExceptionInformation[0];
        record.format("access=%s (%llu)\r\n", type == 0 ? "read" : type == 1 ? "write" : type == 8 ? "execute" : "unknown",
                      static_cast<unsigned long long>(type));
        mapped_address(record, "fault_address", fault.ExceptionInformation[1]);
    }
    for (DWORD i = 0; i < fault.NumberParameters && i < EXCEPTION_MAXIMUM_PARAMETERS; ++i)
        record.format(" exception_info[%lu]=0x%llx\r\n", static_cast<unsigned long>(i),
                      static_cast<unsigned long long>(fault.ExceptionInformation[i]));
    record.format("ContextFlags=0x%08lx EFlags=0x%08lx MxCsr=0x%08lx CS=%04x DS=%04x ES=%04x FS=%04x GS=%04x SS=%04x\r\n",
        static_cast<unsigned long>(context.ContextFlags), static_cast<unsigned long>(context.EFlags),
        static_cast<unsigned long>(context.MxCsr), static_cast<unsigned>(context.SegCs),
        static_cast<unsigned>(context.SegDs), static_cast<unsigned>(context.SegEs),
        static_cast<unsigned>(context.SegFs), static_cast<unsigned>(context.SegGs), static_cast<unsigned>(context.SegSs));
    record.format("RAX=%016llx RBX=%016llx RCX=%016llx RDX=%016llx\r\nRSI=%016llx RDI=%016llx RBP=%016llx RSP=%016llx\r\nR8 =%016llx R9 =%016llx R10=%016llx R11=%016llx\r\nR12=%016llx R13=%016llx R14=%016llx R15=%016llx\r\n",
        static_cast<unsigned long long>(context.Rax), static_cast<unsigned long long>(context.Rbx),
        static_cast<unsigned long long>(context.Rcx), static_cast<unsigned long long>(context.Rdx),
        static_cast<unsigned long long>(context.Rsi), static_cast<unsigned long long>(context.Rdi),
        static_cast<unsigned long long>(context.Rbp), static_cast<unsigned long long>(context.Rsp),
        static_cast<unsigned long long>(context.R8), static_cast<unsigned long long>(context.R9),
        static_cast<unsigned long long>(context.R10), static_cast<unsigned long long>(context.R11),
        static_cast<unsigned long long>(context.R12), static_cast<unsigned long long>(context.R13),
        static_cast<unsigned long long>(context.R14), static_cast<unsigned long long>(context.R15));
    record.format("DR0=%016llx DR1=%016llx DR2=%016llx DR3=%016llx DR6=%016llx DR7=%016llx\r\n",
        static_cast<unsigned long long>(context.Dr0), static_cast<unsigned long long>(context.Dr1),
        static_cast<unsigned long long>(context.Dr2), static_cast<unsigned long long>(context.Dr3),
        static_cast<unsigned long long>(context.Dr6), static_cast<unsigned long long>(context.Dr7));
    if ((context.ContextFlags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT) {
        for (std::size_t i = 0; i < 16; ++i)
            record.format("XMM%u=%016llx%016llx%s", static_cast<unsigned>(i),
                static_cast<unsigned long long>(context.FltSave.XmmRegisters[i].High),
                static_cast<unsigned long long>(context.FltSave.XmmRegisters[i].Low), i % 2 ? "\r\n" : " ");
    }
    // Stack overflows are excluded at entry: even header formatting would
    // consume stack without a per-thread stack guarantee. Every dereference
    // of game/heap addresses in these bounded probes uses RPM.
    {
        const auto start = context.Rip >= 32 ? context.Rip - 32 : context.Rip;
        memory_bytes(record, "RIP window: 32 bytes before, 32 from RIP", start, 64);
        pointer_head(record, "RCX", context.Rcx);
        pointer_head(record, "RAX", context.Rax);
        pointer_head(record, "RDX", context.Rdx);
        pointer_head(record, "R8", context.R8);
        pointer_head(record, "R9", context.R9);
        pointer_head(record, "RIP", context.Rip);
        fault_stack(record, context.Rsp);
        // Persist the fault context before Windows tries to unwind an
        // observer stack through the game's protected control-flow blocks.
        record.literal("FAULT CONTEXT SAVED; observer stack follows\r\n");
        append_record(crash_path, record);
        record.used = 0;
        record.bytes[0] = '\0';
        stack_frames(record);
    }
    record.literal("END FIRST-CHANCE EXCEPTION\r\n\r\n");
    append_record(crash_path, record);
    SetLastError(previous_error);
    InterlockedExchange(&writing_exception, 0);
    return EXCEPTION_CONTINUE_SEARCH;
}

void write_assert_log(const char* file, std::uint32_t line,
                      const char* format, void* arguments) noexcept {
    char buffer[8192]{};
    Record record(buffer, sizeof(buffer));
    timestamp(record);
    record.format("backend=game+0x%llx file_ptr=0x%llx line=%u format_ptr=0x%llx va_list_ptr=0x%llx\r\nfile=",
        static_cast<unsigned long long>(AssertBackendRva),
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(file)),
        static_cast<unsigned>(line),
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(format)),
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(arguments)));
    record.ascii(file);
    record.literal("\r\nformat=");
    record.ascii(format);
    record.literal("\r\nASSERT CAUSE SAVED; observer stack follows\r\n");
    append_record(log_path, record);
    record.used = 0;
    record.bytes[0] = '\0';
    record.literal("stack:");
    void* frames[FrameLimit]{};
    const USHORT count = CaptureStackBackTrace(1, FrameLimit, frames, nullptr);
    for (USHORT i = 0; i < count; ++i) {
        const auto frame = reinterpret_cast<std::uintptr_t>(frames[i]);
        if (frame >= game_base && frame - game_base < GameImageSize) {
            record.format("\r\n %u: game+0x%llx", static_cast<unsigned>(i),
                static_cast<unsigned long long>(frame - game_base));
        } else {
            record.format("\r\n %u: 0x%llx", static_cast<unsigned>(i),
                static_cast<unsigned long long>(frame));
        }
    }
    record.literal("\r\n\r\n");

    // A single bounded append needs no mod/engine lock, even if a native
    // assertion occurred while one of those locks was held.
    append_record(log_path, record);
}

std::uintptr_t assert_hook(const char* file, std::uint32_t line,
                           const char* format, void* arguments) {
    const DWORD previous_error = GetLastError();
    if (!writing_log) {
        writing_log = true;
        write_assert_log(file, line, format, arguments);
        writing_log = false;
    }
    SetLastError(previous_error);
    // Never inspect/format arguments, suppress the assertion, or recover from
    // the original backend. It may terminate the process instead of returning.
    return original_assert(file, line, format, arguments);
}
} // namespace

bool install_assert_diagnostics(std::uintptr_t base,
                                const std::filesystem::path& folder) {
    InstallLock lock;
    if (installed) return game_base == base;
    if (!base || base > std::numeric_limits<std::uintptr_t>::max() - GameImageSize ||
        folder.empty() || !folder.is_absolute()) return false;
    unsigned char prefix[sizeof(AssertPrefix)]{};
    if (!copy(base + AssertBackendRva, prefix, sizeof(prefix)) ||
        std::memcmp(prefix, AssertPrefix, sizeof(prefix)) != 0) return false;
    try {
        log_path = (folder / L"NativeAssert.log").wstring();
        crash_path = (folder / L"NativeCrash.log").wstring();
    } catch (...) {
        return false;
    }
    game_base = base;
    const auto target = reinterpret_cast<void*>(base + AssertBackendRva);
    void* trampoline = nullptr;
    if (MH_CreateHook(target, reinterpret_cast<void*>(&assert_hook), &trampoline) != MH_OK)
        return false;
    original_assert = reinterpret_cast<AssertBackend>(trampoline);
    exception_handler = original_assert ? AddVectoredExceptionHandler(1, observe_exception) : nullptr;
    if (!original_assert || !exception_handler || MH_EnableHook(target) != MH_OK) {
        // Remove only this hook. MinHook belongs to the root runtime.
        if (exception_handler) {
            RemoveVectoredExceptionHandler(exception_handler);
            exception_handler = nullptr;
        }
        if (MH_RemoveHook(target) == MH_OK) original_assert = nullptr;
        return false;
    }
    installed = true;
    char marker_buffer[512]{};
    Record marker(marker_buffer, sizeof(marker_buffer));
    timestamp(marker);
    marker.format("VEH INSTALLED game_base=0x%llx; first-chance observation only; exceptions CONTINUE_SEARCH\r\n\r\n",
                  static_cast<unsigned long long>(game_base));
    append_record(crash_path, marker);
    return true;
}

} // namespace ds2build::native
