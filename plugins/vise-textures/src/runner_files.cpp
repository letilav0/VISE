#include "runner_files.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <unordered_map>

namespace vise_textures::runner_files {

// Set only by the runner-files tests. Runs after the caller's overlapped event is
// reset and before the stock read, so a waiter can prove it stays blocked until the
// patched bytes are in the buffer.
void (*after_event_reset_for_tests)(void* event, void* buffer) noexcept = nullptr;

namespace {

using CreateFn = decltype(&CreateFileW);
using ReadFn = decltype(&ReadFile);
using CloseFn = decltype(&CloseHandle);

// The import slots of one function. A module can name it more than once, by its own
// DLL and by an API set.
struct Import {
    std::array<void**, 4> slots{};
    std::size_t count = 0;
    void* original = nullptr;
    void* in_front = nullptr;  // another mod's function that remove() found in a slot; it may call on to ours
};

Import g_create_import;
Import g_read_import;
Import g_close_import;
std::atomic<CreateFn> g_create{nullptr};
std::atomic<ReadFn> g_read{nullptr};
std::atomic<CloseFn> g_close{nullptr};
std::atomic<ViewOf> g_view_of{nullptr};
std::atomic<Log> g_log{nullptr};
// Counted before g_view_of is looked at, and idle() looks the other way round: both in
// the one order that all threads agree on.
std::atomic<int> g_inside{0};
std::atomic<bool> g_installed{false};
std::atomic<bool> g_uses_ports{false};  // the runner can wait for its reads at a completion port

struct Inside {
    Inside() noexcept { g_inside.fetch_add(1); }
    ~Inside() noexcept { g_inside.fetch_sub(1); }
    Inside(const Inside&) = delete;
    Inside& operator=(const Inside&) = delete;
};

// Handles of files that have a view. A runner may open a file as often as it reads
// from it at once.
struct OpenPool {
    const PoolFileView* view = nullptr;
    bool overlapped = false;
};
std::shared_mutex g_handles_mx;
std::unordered_map<HANDLE, OpenPool> g_handles;

OpenPool pool_of_handle(HANDLE file) noexcept {
    const std::shared_lock lock(g_handles_mx);
    const auto it = g_handles.find(file);
    return it == g_handles.end() ? OpenPool{} : it->second;
}

bool is_pool_path(const wchar_t* path) noexcept {
    constexpr std::size_t kSuffix = 5;  // ".ttpf"
    const std::size_t length = std::wcslen(path);
    return length > kSuffix && _wcsicmp(path + length - kSuffix, L".ttpf") == 0;
}

void log_once(std::atomic<bool>& said, const char* line) noexcept {
    const Log log = g_log.load(std::memory_order_acquire);
    if (log != nullptr && !said.exchange(true)) {
        log(line);
    }
}

HANDLE WINAPI create_file(LPCWSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security,
                          DWORD disposition, DWORD flags, HANDLE like) noexcept {
    const Inside inside;
    const HANDLE file =
        g_create.load(std::memory_order_acquire)(path, access, share, security, disposition, flags, like);
    const DWORD error = GetLastError();
    const bool reads = (access & (GENERIC_READ | FILE_READ_DATA)) != 0u &&
                       (access & (GENERIC_WRITE | FILE_WRITE_DATA)) == 0u;
    const ViewOf view_of = g_view_of.load();
    if (file != INVALID_HANDLE_VALUE && path != nullptr && reads && view_of != nullptr && is_pool_path(path)) {
        if (const PoolFileView* const view = view_of(path)) {
            const bool overlapped = (flags & FILE_FLAG_OVERLAPPED) != 0u;
            if (overlapped && g_uses_ports.load(std::memory_order_acquire)) {
                // Whether a read that ends at once must be told to a port can't be seen from here.
                static std::atomic<bool> said{false};
                log_once(said, "the runner may read texture pools through a completion port, which is not "
                               "supported; texture files in mods/textures were not applied");
            } else {
                try {
                    const std::unique_lock lock(g_handles_mx);
                    g_handles.insert_or_assign(file, OpenPool{view, overlapped});
                } catch (...) {
                    // Out of memory: this handle shows the stock file.
                }
            }
        }
    }
    SetLastError(error);
    return file;
}

BOOL WINAPI close_handle(HANDLE object) noexcept {
    const Inside inside;
    if (pool_of_handle(object).view != nullptr) {
        // Before the handle is closed: another thread may get the same value at once.
        const std::unique_lock lock(g_handles_mx);
        g_handles.erase(object);
    }
    return g_close.load(std::memory_order_acquire)(object);
}

// A read from the stock file that has ended when this returns, on either kind of handle.
BOOL read_stock(ReadFn original, const OpenPool& pool, HANDLE file, LPVOID out, DWORD bytes, DWORD& got,
                LPOVERLAPPED place) noexcept {
    if (!pool.overlapped) {
        return original(file, out, bytes, &got, place);
    }
    // With an event of its own: the caller's must not be set before the changed bytes are in.
    OVERLAPPED mine{};
    mine.Offset = place->Offset;
    mine.OffsetHigh = place->OffsetHigh;
    mine.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (mine.hEvent == nullptr) {
        return FALSE;
    }
    BOOL ok = original(file, out, bytes, nullptr, &mine);
    if (ok || GetLastError() == ERROR_IO_PENDING) {
        ok = GetOverlappedResult(file, &mine, &got, TRUE);
    }
    const DWORD error = GetLastError();
    g_close.load(std::memory_order_acquire)(mine.hEvent);
    SetLastError(error);
    return ok;
}

// Tells the caller's structure and event that the read has ended.
void finish(LPOVERLAPPED place, DWORD got) noexcept {
    place->Internal = 0u;  // STATUS_SUCCESS
    place->InternalHigh = got;
    if (place->hEvent != nullptr) {
        SetEvent(place->hEvent);
    }
}

BOOL WINAPI read_file(HANDLE file, LPVOID out, DWORD bytes, LPDWORD done, LPOVERLAPPED place) noexcept {
    const Inside inside;
    const ReadFn original = g_read.load(std::memory_order_acquire);
    const OpenPool pool = pool_of_handle(file);
    const PoolFileView* const view = pool.view;
    if (view == nullptr) {
        return original(file, out, bytes, done, place);
    }
    if (done != nullptr) {
        *done = 0u;  // as ReadFile does before anything can fail
    }
    if (place == nullptr) {
        static std::atomic<bool> said{false};
        log_once(said, "the runner reads texture pools without saying where, which is not supported");
        return original(file, out, bytes, done, place);
    }
    const std::uint64_t at = (static_cast<std::uint64_t>(place->OffsetHigh) << 32u) | place->Offset;
    if (!view->changes(at, bytes)) {
        return original(file, out, bytes, done, place);
    }

    // The part that the stock file has comes first. Windows fails a read that starts at
    // the end of the file, and that is where the new data begins.
    std::uint64_t stock = at < view->stock_size() ? view->stock_size() - at : 0u;
    if (stock > bytes) {
        stock = bytes;
    }
    if (pool.overlapped && place->hEvent != nullptr) {
        // A reused manual-reset event can already be signaled. Clear it before the stock
        // read so a waiter cannot run before the patched bytes are stored.
        ResetEvent(place->hEvent);
        if (after_event_reset_for_tests != nullptr) {
            after_event_reset_for_tests(place->hEvent, out);
        }
    }
    if (stock != 0u) {
        // All of it is asked for: a file opened without buffering takes whole sectors only.
        DWORD got = 0u;
        if (!read_stock(original, pool, file, out, bytes, got, place)) {
            return FALSE;
        }
        if (got != stock) {
            if (done != nullptr) {
                *done = got;
            }
            if (pool.overlapped) {
                finish(place, got);  // read_stock() had a structure of its own
            }
            return TRUE;
        }
    }
    const auto got = static_cast<DWORD>(
        view->apply(at, std::span(static_cast<std::uint8_t*>(out), static_cast<std::size_t>(bytes))));
    if (got == 0u && bytes != 0u) {
        SetLastError(ERROR_HANDLE_EOF);
        return FALSE;
    }
    if (done != nullptr) {
        *done = got;
    }
    if (view->has_new_data(at, got)) {
        static std::atomic<bool> said{false};
        log_once(said, "the runner read new texture data");
    }
    if (!pool.overlapped) {
        // As Windows leaves it after such a read. The stock part, if any, has moved the
        // file's position only to the stock end.
        LARGE_INTEGER position{};
        position.QuadPart = static_cast<LONGLONG>(at + got);
        (void)SetFilePointerEx(file, position, nullptr, FILE_BEGIN);
    }
    finish(place, got);
    return TRUE;
}

bool set_slot(void** slot, void* function) noexcept {
    DWORD protection = 0u;
    if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &protection)) {
        return false;
    }
    InterlockedExchangePointer(slot, function);
    DWORD ignored = 0u;
    VirtualProtect(slot, sizeof(*slot), protection, &ignored);
    return true;
}

// Fills `out` with the module's import slots for a function of the Win32 file API.
bool find_import(HMODULE module, const char* function, Import& out) noexcept {
    out = Import{};
    auto* const base = reinterpret_cast<std::uint8_t*>(module);
    const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return false;
    }
    const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        return false;
    }
    const auto& directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (directory.VirtualAddress == 0u) {
        return false;
    }
    const auto* library = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + directory.VirtualAddress);
    for (; library->Name != 0u; ++library) {
        const char* const name = reinterpret_cast<const char*>(base + library->Name);
        if (library->OriginalFirstThunk == 0u ||
            (_stricmp(name, "kernel32.dll") != 0 && _stricmp(name, "kernelbase.dll") != 0 &&
             _strnicmp(name, "api-ms-win-core-", 16u) != 0)) {
            continue;
        }
        const auto* names = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + library->OriginalFirstThunk);
        auto* slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + library->FirstThunk);
        for (; names->u1.AddressOfData != 0u; ++names, ++slots) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) {
                continue;
            }
            const auto* const by_name =
                reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            if (std::strcmp(reinterpret_cast<const char*>(by_name->Name), function) != 0) {
                continue;
            }
            if (out.count == out.slots.size()) {
                return false;
            }
            auto** const slot = reinterpret_cast<void**>(&slots->u1.Function);
            if (out.count != 0u && *slot != out.original) {
                return false;  // led to different places already: another mod is in one of them
            }
            out.original = *slot;
            out.slots[out.count++] = slot;
        }
    }
    return out.count != 0u && out.original != nullptr;
}

bool replace(const Import& import, void* function) noexcept {
    for (std::size_t i = 0; i < import.count; ++i) {
        if (!set_slot(import.slots[i], function)) {
            for (std::size_t k = 0; k < i; ++k) {
                set_slot(import.slots[k], import.original);
            }
            return false;
        }
    }
    return true;
}

// Only where the slot still leads here: another mod may have been put in front since.
void restore(const Import& import, void* function) noexcept {
    for (std::size_t i = 0; i < import.count; ++i) {
        if (*import.slots[i] == function) {
            set_slot(import.slots[i], import.original);
        }
    }
}

// For remove() alone: ours was in the slot until now, so what stands there may call on to
// it. What a failed install() finds need not.
void remember_in_front(Import& import, void* function) noexcept {
    for (std::size_t i = 0; i < import.count; ++i) {
        if (*import.slots[i] != function && *import.slots[i] != import.original) {
            import.in_front = *import.slots[i];
        }
    }
}

// Leads the slots of one import to `function`, or keeps it where another mod still calls
// it from: the slot holds that mod's function then (or ours, if the mod has gone again),
// and calling on to it from ours would never end. Any other function there may lead to
// ours or not, so it is left alone.
template <typename Fn>
bool take(Import& import, const Import& found, std::atomic<Fn>& target, void* function) noexcept {
    if (import.in_front != nullptr && found.original != import.original) {
        return found.original == import.in_front || found.original == function;
    }
    import = found;
    target.store(reinterpret_cast<Fn>(import.original), std::memory_order_release);
    return replace(import, function);
}

}  // namespace

HMODULE find_runner() noexcept {
    for (const wchar_t* const name : {L"hustler_game.dll", L"tequila_native.dll",
                                     L"darner_native.dll", L"suspect_native.dll",
                                     L"clancy_native.dll", L"bloody.dll",
                                     L"vesper_engine.dll"}) {
        if (const HMODULE module = GetModuleHandleW(name)) {
            return module;
        }
    }
    return nullptr;
}

std::string install(HMODULE runner, ViewOf view_of, Log log) {
    if (runner == nullptr || view_of == nullptr) {
        return "no runner module";
    }
    if (g_installed.load(std::memory_order_acquire)) {
        g_log.store(log, std::memory_order_release);
        return {};
    }
    Import create;
    Import read;
    Import close;
    if (!find_import(runner, "CreateFileW", create) || !find_import(runner, "ReadFile", read) ||
        !find_import(runner, "CloseHandle", close)) {
        return "the runner does not import CreateFileW, ReadFile and CloseHandle";
    }
    Import port;
    g_uses_ports.store(find_import(runner, "CreateIoCompletionPort", port), std::memory_order_release);
    g_log.store(log, std::memory_order_release);
    g_view_of.store(view_of);
    // CreateFileW last: until it is in, the other two know no handle and only pass on.
    if (!take(g_close_import, close, g_close, reinterpret_cast<void*>(&close_handle)) ||
        !take(g_read_import, read, g_read, reinterpret_cast<void*>(&read_file)) ||
        !take(g_create_import, create, g_create, reinterpret_cast<void*>(&create_file))) {
        restore(g_read_import, reinterpret_cast<void*>(&read_file));
        restore(g_close_import, reinterpret_cast<void*>(&close_handle));
        g_view_of.store(nullptr);
        return "the runner's imports cannot be changed";
    }
    g_installed.store(true, std::memory_order_release);
    return {};
}

void remove() noexcept {
    if (!g_installed.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    remember_in_front(g_create_import, reinterpret_cast<void*>(&create_file));
    remember_in_front(g_read_import, reinterpret_cast<void*>(&read_file));
    remember_in_front(g_close_import, reinterpret_cast<void*>(&close_handle));
    restore(g_create_import, reinterpret_cast<void*>(&create_file));
    restore(g_read_import, reinterpret_cast<void*>(&read_file));
    restore(g_close_import, reinterpret_cast<void*>(&close_handle));
    g_view_of.store(nullptr);
    const ULONGLONG since = GetTickCount64();
    while (g_inside.load(std::memory_order_acquire) > 0 && GetTickCount64() - since < 500u) {
        Sleep(1u);
    }
    const std::unique_lock lock(g_handles_mx);
    g_handles.clear();
}

bool idle() noexcept {
    if (g_installed.load(std::memory_order_acquire) || g_view_of.load() != nullptr) {
        return false;
    }
    // One that was on its way in when remove() stopped waiting may have come since. The
    // lock is held for the count too: whoever still has to put a handle in is inside.
    const std::unique_lock lock(g_handles_mx);
    g_handles.clear();
    return g_inside.load() == 0;
}

}  // namespace vise_textures::runner_files
