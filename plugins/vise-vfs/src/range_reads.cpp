#include "range_reads.hpp"

#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
#  define VISE_RANGE_READS_WIN64 1
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <Windows.h>
#else
#  define VISE_RANGE_READS_WIN64 0
#endif

#include <array>
#include <atomic>
#include <cstring>
#include <cwchar>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace vise_vfs::range_reads {

namespace {

namespace br = byte_ranges;

std::mutex g_snapshot_mx;
std::shared_ptr<const br::Snapshot> g_snapshot;
std::atomic<std::uint64_t> g_generation{0u};
std::atomic<bool> g_have_ranges{false};

std::atomic<LogFn> g_log{nullptr};
std::atomic<void*> g_log_user{nullptr};

std::atomic<std::uint64_t> g_file_reads{0u};
std::atomic<std::uint64_t> g_ds_reads{0u};
std::atomic<std::uint64_t> g_ds_bytes{0u};

#if VISE_RANGE_READS_WIN64

std::shared_ptr<const br::Snapshot> snapshot(std::uint64_t* generation = nullptr) {
    std::lock_guard lock(g_snapshot_mx);
    if (generation != nullptr) {
        *generation = g_generation.load(std::memory_order_relaxed);
    }
    return g_snapshot;
}

void log_line(const std::string& line) noexcept {
    const LogFn log = g_log.load(std::memory_order_acquire);
    if (log != nullptr) {
        log(line.c_str(), g_log_user.load(std::memory_order_acquire));
    }
}

// One line per (what, title file) for the session; at most 256 of them.
void log_once(std::string_view what, const std::string& key, const std::string& line) noexcept {
    static std::mutex mx;
    static std::unordered_set<std::string> said;
    try {
        {
            std::lock_guard lock(mx);
            if (said.size() >= 256u || !said.insert(std::string(what) + '\n' + key).second) {
                return;
            }
        }
        log_line(line);
    } catch (...) {
    }
}

std::atomic<int> g_inside{0};

struct Inside {
    Inside() noexcept { g_inside.fetch_add(1, std::memory_order_acq_rel); }
    ~Inside() noexcept { g_inside.fetch_sub(1, std::memory_order_release); }
    Inside(const Inside&) = delete;
    Inside& operator=(const Inside&) = delete;
};

bool readable(const void* p, std::size_t n, bool exec) noexcept {
    if (p == nullptr || n == 0u) {
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(p, &mbi, sizeof(mbi)) == 0 || mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0u) {
        return false;
    }
    if (exec && (mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                                PAGE_EXECUTE_WRITECOPY)) == 0u) {
        return false;
    }
    const auto begin = reinterpret_cast<std::uintptr_t>(p);
    const auto region = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
    return begin >= region && n <= mbi.RegionSize - (begin - region);
}

// Another mod can put itself in front of a slot after us and keep calling on to us, so
// this module stays mapped once a hook went in, as the fiDevice hook keeps it.
bool pin_self() noexcept {
    HMODULE self = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                              reinterpret_cast<LPCWSTR>(&pin_self), &self) != 0;
}

bool set_slot(void** slot, void* function) noexcept {
    DWORD protection = 0u;
    if (VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &protection) == 0) {
        return false;
    }
    InterlockedExchangePointer(slot, function);
    DWORD ignored = 0u;
    VirtualProtect(slot, sizeof(*slot), protection, &ignored);
    FlushInstructionCache(GetCurrentProcess(), slot, sizeof(*slot));
    return true;
}

// Which file is at a path and which version of it: volume serial, file index, size
// and change time (which writes to the file move).
using StockStamp = std::array<std::uint64_t, 4>;
constexpr std::size_t kStampSize = 2u;

bool stamp_of(HANDLE h, StockStamp& out) noexcept {
    BY_HANDLE_FILE_INFORMATION info{};
    FILE_BASIC_INFO basic{};
    if (GetFileInformationByHandle(h, &info) == 0 ||
        GetFileInformationByHandleEx(h, FileBasicInfo, &basic, sizeof(basic)) == 0) {
        return false;
    }
    out = {info.dwVolumeSerialNumber,
           (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32u) | info.nFileIndexLow,
           (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32u) | info.nFileSizeLow,
           static_cast<std::uint64_t>(basic.ChangeTime.QuadPart)};
    return true;
}

// The stamp of the file now at `path`, through an attributes-only handle.
bool stock_stamp(const std::wstring& path, StockStamp& out) noexcept {
    const HANDLE h = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    const bool ok = stamp_of(h, out);
    CloseHandle(h);
    return ok;
}

// Nothing is at `path`, or its drive or folder does not exist. Not true for a file that
// is there but cannot be opened.
bool path_missing(const std::wstring& path) noexcept {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    const DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND || error == ERROR_INVALID_DRIVE;
}

// The stock bytes of a window, read from the file at `path` (DsFile::stock)
// through vise-vfs' own handle: read-only, shared, never through the hooked imports.
// False when the file there is no longer the one `expected` was taken of, or that
// version of it.
bool read_stock_window(const std::wstring& path, const StockStamp& expected, std::uint64_t at,
                       std::span<std::uint8_t> out) noexcept {
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    StockStamp now{};
    bool ok = stamp_of(h, now) && now == expected;
    std::size_t done = 0u;
    while (ok && done < out.size()) {
        OVERLAPPED place{};
        const std::uint64_t pos = at + done;
        place.Offset = static_cast<DWORD>(pos & 0xFFFFFFFFu);
        place.OffsetHigh = static_cast<DWORD>(pos >> 32u);
        const std::size_t left = out.size() - done;
        const DWORD want = left > (1u << 30) ? (1u << 30) : static_cast<DWORD>(left);
        DWORD got = 0u;
        if (ReadFile(h, out.data() + done, want, &got, &place) == 0 || got == 0u) {
            ok = false;
            break;
        }
        done += got;
    }
    CloseHandle(h);
    return ok;
}

std::string narrow(const wchar_t* path) {
    std::string out;
    if (path == nullptr) {
        return out;
    }
    const int n = WideCharToMultiByte(CP_UTF8, 0, path, -1, nullptr, 0, nullptr, nullptr);
    if (n > 1) {
        out.resize(static_cast<std::size_t>(n));
        WideCharToMultiByte(CP_UTF8, 0, path, -1, out.data(), n, nullptr, nullptr);
        out.pop_back();
    }
    return out;
}

// `path` made absolute against the current directory, with `.` and `..` applied,
// as Windows itself resolves it when it opens the file. The path as given when
// that fails.
std::wstring full_path(const wchar_t* path) {
    std::wstring out(MAX_PATH, L'\0');
    for (int tries = 0; tries < 2; ++tries) {
        const DWORD n = GetFullPathNameW(path, static_cast<DWORD>(out.size()), out.data(), nullptr);
        if (n == 0u) {
            break;
        }
        if (n < out.size()) {
            out.resize(n);
            return out;
        }
        out.assign(n, L'\0');
    }
    return std::wstring(path);
}

// ---- Win32 file imports ---------------------------------------------------------------------

using CreateFn = decltype(&CreateFileW);
using ReadFn = decltype(&ReadFile);
using CloseFn = decltype(&CloseHandle);
using CancelFn = decltype(&CancelIoEx);

struct Import {
    std::array<void**, 4> slots{};
    std::size_t count = 0u;
    void* original = nullptr;
};

// Fills `out` with the module's import slots for a function of the Win32 file API.
bool find_import(HMODULE module, const char* function, Import& out) noexcept {
    out = Import{};
    auto* const base = reinterpret_cast<std::uint8_t*>(module);
    const auto* const dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (!readable(dos, sizeof(*dos), false) || dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return false;
    }
    const auto* const nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (!readable(nt, sizeof(*nt), false) || nt->Signature != IMAGE_NT_SIGNATURE) {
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
            const auto* const by_name = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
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

// The title image, then the runners that read title files with file code of their own.
constexpr std::size_t kModules = 6u;
constexpr std::array<const wchar_t*, kModules> kRunnerModules = {nullptr, L"hustler_game.dll",
                                                                 L"tequila_native.dll",
                                                                 L"clancy_native.dll",
                                                                 L"bloody.dll",
                                                                 L"vesper_engine.dll"};

struct ModuleHooks {
    HMODULE module = nullptr;
    Import create;
    Import read;
    Import close;
    Import cancel;  // CancelIoEx, when the module imports it
    std::atomic<CreateFn> o_create{nullptr};
    std::atomic<ReadFn> o_read{nullptr};
    std::atomic<CloseFn> o_close{nullptr};
    std::atomic<CancelFn> o_cancel{nullptr};
    bool uses_ports = false;
    bool installed = false;
};

std::array<ModuleHooks, kModules> g_modules;
std::mutex g_install_mx;
std::atomic<bool> g_file_hooks{false};

// Every read-only handle the hooked modules open while the hooks are in, with its full
// path. Which title file (if any) a handle reads is decided at its first read after
// each change of the ranges, so a Rescan that adds ranges reaches files already open.
struct OpenFile {
    std::wstring path;
    bool overlapped = false;
    bool port_module = false;
    std::uint64_t generation = ~std::uint64_t{0};  // ranges generation `key` was decided for
    std::string key;                               // title file, empty for none
};
constexpr std::size_t kMaxTrackedHandles = 65536u;
std::shared_mutex g_handles_mx;
std::unordered_map<HANDLE, OpenFile> g_handles;
std::atomic<std::size_t> g_handle_count{0u};

void note_open(HANDLE file, const wchar_t* path, DWORD flags, bool uses_ports) noexcept {
    try {
        OpenFile entry{full_path(path), (flags & FILE_FLAG_OVERLAPPED) != 0u, uses_ports, ~std::uint64_t{0}, {}};
        const std::unique_lock lock(g_handles_mx);
        if (g_handles.size() >= kMaxTrackedHandles && g_handles.find(file) == g_handles.end()) {
            log_once("handles", {}, "[vise-vfs] byte ranges: more than 65536 files open; files opened from now "
                                    "on are read stock");
            return;
        }
        g_handles.insert_or_assign(file, std::move(entry));
        g_handle_count.store(g_handles.size(), std::memory_order_release);
    } catch (...) {
        // Out of memory: this handle reads the stock file.
    }
}

// The title file `file` reads under the ranges of `generation`, or nullptr.
const br::TitleFile* ranged_file(HANDLE file, const br::Snapshot& snap, std::uint64_t generation,
                                 bool& overlapped) noexcept {
    try {
        OpenFile copy;
        {
            const std::shared_lock lock(g_handles_mx);
            const auto it = g_handles.find(file);
            if (it == g_handles.end()) {
                return nullptr;
            }
            overlapped = it->second.overlapped;
            if (it->second.generation == generation) {
                return it->second.key.empty() ? nullptr : snap.find_key(it->second.key);
            }
            copy = it->second;
        }
        const br::TitleFile* tf = snap.match_open_path(copy.path);
        if (tf != nullptr) {
            LARGE_INTEGER size{};
            if (GetFileSizeEx(file, &size) == 0 || static_cast<std::uint64_t>(size.QuadPart) != tf->size) {
                log_once("size", tf->key,
                         "[vise-vfs] byte ranges: " + narrow(copy.path.c_str()) + " is not the size " + tf->rel +
                             " had when the ranges were loaded; its reads are not changed");
                tf = nullptr;
            } else if (copy.overlapped && copy.port_module) {
                log_once("port", tf->key,
                         "[vise-vfs] byte ranges: " + tf->rel +
                             " is opened for reads that may finish at a completion port, which is not supported; "
                             "its reads are not changed");
                tf = nullptr;
            } else {
                log_once("open", tf->key,
                         "[vise-vfs] byte ranges: serving " + tf->rel + " to " + narrow(copy.path.c_str()));
            }
        }
        {
            const std::unique_lock lock(g_handles_mx);
            if (const auto it = g_handles.find(file); it != g_handles.end()) {
                it->second.generation = generation;
                it->second.key = tf != nullptr ? tf->key : std::string{};
            }
        }
        return tf;
    } catch (...) {
        return nullptr;
    }
}

// Ranged overlapped reads run under an OVERLAPPED of vise-vfs. A CancelIoEx that names
// the caller's structure is passed on with ours, so it still cancels that one read.
std::mutex g_pending_mx;
std::unordered_map<const OVERLAPPED*, OVERLAPPED*> g_pending;

struct PendingRead {
    const OVERLAPPED* caller = nullptr;
    bool registered = false;
    PendingRead(const OVERLAPPED* place, OVERLAPPED* mine) noexcept : caller(place) {
        try {
            const std::lock_guard lock(g_pending_mx);
            g_pending.insert_or_assign(place, mine);
            registered = true;
        } catch (...) {
        }
    }
    ~PendingRead() noexcept {
        if (registered) {
            try {
                const std::lock_guard lock(g_pending_mx);
                g_pending.erase(caller);
            } catch (...) {
            }
        }
    }
    PendingRead(const PendingRead&) = delete;
    PendingRead& operator=(const PendingRead&) = delete;
};

// A stock read that has ended when this returns, on either kind of handle.
BOOL read_stock(ReadFn original, CloseFn close, bool overlapped, HANDLE file, LPVOID out, DWORD bytes, DWORD& got,
                LPOVERLAPPED place) noexcept {
    if (!overlapped) {
        return original(file, out, bytes, &got, place);
    }
    // With an event of its own: the caller's must not be set before the range bytes are in.
    OVERLAPPED mine{};
    mine.Offset = place->Offset;
    mine.OffsetHigh = place->OffsetHigh;
    mine.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (mine.hEvent == nullptr) {
        return FALSE;
    }
    BOOL ok = FALSE;
    {
        const PendingRead pending(place, &mine);
        ok = original(file, out, bytes, nullptr, &mine);
        if (ok || GetLastError() == ERROR_IO_PENDING) {
            ok = GetOverlappedResult(file, &mine, &got, TRUE);
        }
    }
    const DWORD error = GetLastError();
    close(mine.hEvent);
    SetLastError(error);
    return ok;
}

void finish(LPOVERLAPPED place, DWORD got) noexcept {
    place->Internal = 0u;  // STATUS_SUCCESS
    place->InternalHigh = got;
    if (place->hEvent != nullptr) {
        SetEvent(place->hEvent);
    }
}

template <std::size_t M>
HANDLE WINAPI create_file(LPCWSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security, DWORD disposition,
                          DWORD flags, HANDLE like) noexcept {
    const Inside inside;
    ModuleHooks& m = g_modules[M];
    const HANDLE file = m.o_create.load(std::memory_order_acquire)(path, access, share, security, disposition, flags,
                                                                   like);
    const DWORD error = GetLastError();
    const bool reads_only = (access & (GENERIC_READ | FILE_READ_DATA)) != 0u &&
                            (access & (GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA)) == 0u;
    if (file != INVALID_HANDLE_VALUE && path != nullptr && reads_only) {
        note_open(file, path, flags, m.uses_ports);
    }
    SetLastError(error);
    return file;
}

template <std::size_t M>
BOOL WINAPI close_handle(HANDLE object) noexcept {
    const Inside inside;
    if (g_handle_count.load(std::memory_order_acquire) != 0u) {
        try {
            // Before the handle is closed: another thread may get the same value at once.
            const std::unique_lock lock(g_handles_mx);
            g_handles.erase(object);
            g_handle_count.store(g_handles.size(), std::memory_order_release);
        } catch (...) {
        }
    }
    return g_modules[M].o_close.load(std::memory_order_acquire)(object);
}

template <std::size_t M>
BOOL WINAPI cancel_io_ex(HANDLE file, LPOVERLAPPED place) noexcept {
    const Inside inside;
    const CancelFn original = g_modules[M].o_cancel.load(std::memory_order_acquire);
    if (place != nullptr) {
        try {
            // Held across the call: the read cannot drop its structure meanwhile.
            const std::lock_guard lock(g_pending_mx);
            if (const auto it = g_pending.find(place); it != g_pending.end()) {
                return original(file, it->second);
            }
        } catch (...) {
        }
    }
    return original(file, place);
}

template <std::size_t M>
BOOL WINAPI read_file(HANDLE file, LPVOID out, DWORD bytes, LPDWORD done, LPOVERLAPPED place) noexcept {
    const Inside inside;
    ModuleHooks& m = g_modules[M];
    const ReadFn original = m.o_read.load(std::memory_order_acquire);
    if (bytes == 0u || out == nullptr || g_handle_count.load(std::memory_order_acquire) == 0u ||
        !g_have_ranges.load(std::memory_order_acquire)) {
        return original(file, out, bytes, done, place);
    }
    std::shared_ptr<const br::Snapshot> snap;
    std::uint64_t generation = 0u;
    try {
        snap = snapshot(&generation);
    } catch (...) {
    }
    bool overlapped = false;
    const br::TitleFile* const tf = snap ? ranged_file(file, *snap, generation, overlapped) : nullptr;
    if (tf == nullptr || (overlapped && place == nullptr)) {
        return original(file, out, bytes, done, place);
    }
    std::uint64_t at = 0u;
    if (place != nullptr) {
        at = (static_cast<std::uint64_t>(place->OffsetHigh) << 32u) | place->Offset;
    } else {
        LARGE_INTEGER zero{};
        LARGE_INTEGER pos{};
        if (SetFilePointerEx(file, zero, &pos, FILE_CURRENT) == 0) {
            return original(file, out, bytes, done, place);
        }
        at = static_cast<std::uint64_t>(pos.QuadPart);
    }
    if (!tf->ranges.touches(at, bytes)) {
        return original(file, out, bytes, done, place);
    }
    if (done != nullptr) {
        *done = 0u;
    }
    if (overlapped && place->hEvent != nullptr) {
        // A reused manual-reset event can already be signaled. Clear it so a waiter
        // cannot run before the range bytes are in the buffer.
        ResetEvent(place->hEvent);
    }
    DWORD got = 0u;
    if (!read_stock(original, m.o_close.load(std::memory_order_acquire), overlapped, file, out, bytes, got, place)) {
        return FALSE;
    }
    tf->ranges.splice(at, std::span(static_cast<std::uint8_t*>(out), static_cast<std::size_t>(got)));
    if (done != nullptr) {
        *done = got;
    }
    if (place != nullptr) {
        finish(place, got);
    }
    if (g_file_reads.fetch_add(1u, std::memory_order_relaxed) == 0u) {
        try {
            log_line("[vise-vfs] byte ranges: first read of " + tf->rel + " served (file read at " +
                     std::to_string(at) + ", " + std::to_string(got) + " bytes)");
        } catch (...) {
        }
    }
    return TRUE;
}

template <std::size_t M>
std::string install_module() {
    ModuleHooks& m = g_modules[M];
    if (m.installed || m.module == nullptr) {
        return {};
    }
    Import create;
    Import read;
    Import close;
    if (!find_import(m.module, "CreateFileW", create) || !find_import(m.module, "ReadFile", read) ||
        !find_import(m.module, "CloseHandle", close)) {
        return "the module does not import CreateFileW, ReadFile and CloseHandle, or another mod changed them";
    }
    Import cancel;
    const bool has_cancel = find_import(m.module, "CancelIoEx", cancel);
    Import port;
    m.uses_ports = find_import(m.module, "CreateIoCompletionPort", port);
    m.create = create;
    m.read = read;
    m.close = close;
    m.cancel = has_cancel ? cancel : Import{};
    m.o_create.store(reinterpret_cast<CreateFn>(create.original), std::memory_order_release);
    m.o_read.store(reinterpret_cast<ReadFn>(read.original), std::memory_order_release);
    m.o_close.store(reinterpret_cast<CloseFn>(close.original), std::memory_order_release);
    m.o_cancel.store(has_cancel ? reinterpret_cast<CancelFn>(cancel.original) : nullptr, std::memory_order_release);
    // CreateFileW last: until it is in, the others know no handle and only pass on.
    if (!replace(m.close, reinterpret_cast<void*>(&close_handle<M>)) ||
        (has_cancel && !replace(m.cancel, reinterpret_cast<void*>(&cancel_io_ex<M>))) ||
        !replace(m.read, reinterpret_cast<void*>(&read_file<M>)) ||
        !replace(m.create, reinterpret_cast<void*>(&create_file<M>))) {
        restore(m.read, reinterpret_cast<void*>(&read_file<M>));
        restore(m.cancel, reinterpret_cast<void*>(&cancel_io_ex<M>));
        restore(m.close, reinterpret_cast<void*>(&close_handle<M>));
        return "the module's imports cannot be changed";
    }
    m.installed = true;
    return {};
}

template <std::size_t M>
void remove_module() noexcept {
    ModuleHooks& m = g_modules[M];
    if (!m.installed) {
        return;
    }
    restore(m.create, reinterpret_cast<void*>(&create_file<M>));
    restore(m.read, reinterpret_cast<void*>(&read_file<M>));
    restore(m.cancel, reinterpret_cast<void*>(&cancel_io_ex<M>));
    restore(m.close, reinterpret_cast<void*>(&close_handle<M>));
    m.installed = false;
}

// ---- DirectStorage --------------------------------------------------------------------------
// Layout, import slot and vtable slots as vise-textures uses them on 1.0.2.1.

struct DsRequest {
    std::uint64_t options;
    void* destination;
    std::uint64_t page_offset;
    std::uint32_t destination_size;
    std::uint32_t pad0;
    const void* source;
    std::uint64_t offset;
    std::uint32_t source_size;
    std::uint32_t intermediate_size;
    std::uint64_t tag;
    const char* name;
};
static_assert(sizeof(DsRequest) == 0x48, "DirectStorage request layout");

struct DsQueueDesc {
    std::uint64_t source_type;
    std::uint16_t capacity;
    std::int8_t priority;
    const char* name;
    std::uint64_t unknown;
};

using GetFactoryFn = HRESULT (*)(const GUID*, void**);
using OpenFileFn = HRESULT (*)(void*, const wchar_t*, const GUID*, void**);
using CreateQueueFn = HRESULT (*)(void*, const DsQueueDesc*, const GUID*, void**);
using EnqueueFn = void (*)(void*, const DsRequest*);

constexpr std::uintptr_t kGetFactoryIatRva = 0x6793FB8;  // the title's import slot for DStorageGetFactory
constexpr GUID kFactoryIid = {0x62959D11, 0xD45F, 0x4884, {0xA0, 0xA3, 0xF7, 0x86, 0x2E, 0xA2, 0x43, 0xAE}};
constexpr int kOpenFileSlot = 4;
constexpr int kCreateQueueSlot = 10;
constexpr int kEnqueueSlot = 3;
constexpr std::uint64_t kZlibFlag = 1;
constexpr std::uint64_t kMemorySourceFlag = 1ull << 22;
constexpr std::size_t kMaxPathChars = 1024;
constexpr std::uint64_t kMaxServedBytes = 256ull << 20;

constexpr std::size_t kMaxQueueHooks = 8;
struct QueueHookEntry {
    void** vtable = nullptr;
    void** slot = nullptr;
    EnqueueFn original = nullptr;
};
std::array<QueueHookEntry, kMaxQueueHooks> g_queue_hooks{};
std::atomic<std::size_t> g_queue_hook_count{0};
std::mutex g_ds_mx;
std::atomic<OpenFileFn> g_open_file{nullptr};
std::atomic<CreateQueueFn> g_create_queue{nullptr};
void** g_open_file_slot = nullptr;
void** g_create_queue_slot = nullptr;
std::atomic<bool> g_ds_hooks{false};

// Every IDStorageFile the factory hands out while the hooks are in, with the full path
// it was opened with. Like Win32 handles, which title file (if any) it reads is decided
// at its first read after each change of the ranges. There is no close hook: an
// address handed out again belongs to the newer open, which replaces the entry.
// `stamp` is the file at `stock` right after the title opened it (while ranges are
// loaded; else, and when `stock` is not `path`, at the title's first read of it while
// they are), and is what its stock bytes must come from.
struct DsFile {
    std::wstring path;
    std::wstring stock;  // where its stock bytes are read: `path`, or br::stock_read_path()'s title file
    std::uint64_t generation = ~std::uint64_t{0};
    std::string key;
    StockStamp stamp{};
    bool stamped = false;
};
constexpr std::size_t kMaxDsFiles = 65536u;
std::shared_mutex g_ds_files_mx;
std::unordered_map<const void*, DsFile> g_ds_files;
std::atomic<std::size_t> g_ds_file_count{0u};

// Answers handed to the queue: kept for the process lifetime, as the queue may read
// them after Enqueue returns. Keyed by the file the stock bytes are read
// from and its stamp, the window, and the digest of the range bytes inside it, so a
// Rescan that leaves a window as it was reuses its answer instead of charging the
// budget again, and a file changed at that path gets a new one.
using ServedKey = std::tuple<std::wstring, StockStamp, std::uint64_t, std::uint32_t, br::Sha256>;
std::mutex g_served_mx;
std::map<ServedKey, std::unique_ptr<std::vector<std::uint8_t>>> g_served;

bool seh_read_ptr(void** dst, void* const* src) noexcept {
    __try {
        *dst = *src;
        return *dst != nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool seh_copy_request(DsRequest* dst, const DsRequest* src) noexcept {
    __try {
        *dst = *src;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool seh_copy_path(wchar_t* dst, std::size_t cap, const wchar_t* src) noexcept {
    __try {
        std::size_t n = 0;
        while (n + 1u < cap && src[n] != L'\0') {
            dst[n] = src[n];
            ++n;
        }
        dst[n] = L'\0';
        return n > 0u && src[n] == L'\0';
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

HRESULT seh_call_get_factory(GetFactoryFn fn, const GUID* iid, void** obj) noexcept {
    __try {
        return fn != nullptr ? fn(iid, obj) : E_FAIL;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return E_FAIL;
    }
}

HRESULT seh_call_open_file(OpenFileFn fn, void* factory, const wchar_t* path, const GUID* iid, void** obj) noexcept {
    __try {
        return fn != nullptr ? fn(factory, path, iid, obj) : E_FAIL;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return E_FAIL;
    }
}

HRESULT seh_call_create_queue(CreateQueueFn fn, void* factory, const DsQueueDesc* desc, const GUID* iid,
                              void** obj) noexcept {
    __try {
        return fn != nullptr ? fn(factory, desc, iid, obj) : E_FAIL;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return E_FAIL;
    }
}

void seh_call_enqueue(EnqueueFn fn, void* queue, const DsRequest* req) noexcept {
    __try {
        if (fn != nullptr) {
            fn(queue, req);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

EnqueueFn find_original_enqueue(void* queue) noexcept {
    const std::size_t count = g_queue_hook_count.load(std::memory_order_acquire);
    if (count == 0u) {
        return nullptr;
    }
    void* vtable = nullptr;
    if (queue != nullptr && seh_read_ptr(&vtable, static_cast<void* const*>(queue))) {
        for (std::size_t i = 0; i < count && i < kMaxQueueHooks; ++i) {
            if (g_queue_hooks[i].vtable == static_cast<void**>(vtable)) {
                return g_queue_hooks[i].original;
            }
        }
    }
    return g_queue_hooks[0].original;
}

void ds_enqueue(void* queue, const DsRequest* r) noexcept;

bool hook_queue_vtable_locked(void** qm) noexcept {
    if (!readable(qm, sizeof(void*) * (kEnqueueSlot + 1), false) || !readable(qm[kEnqueueSlot], 1, true)) {
        return false;
    }
    if (qm[kEnqueueSlot] == reinterpret_cast<void*>(&ds_enqueue)) {
        return true;
    }
    const std::size_t count = g_queue_hook_count.load(std::memory_order_relaxed);
    for (std::size_t i = 0; i < count && i < kMaxQueueHooks; ++i) {
        if (g_queue_hooks[i].vtable == qm) {
            return set_slot(&qm[kEnqueueSlot], reinterpret_cast<void*>(&ds_enqueue));
        }
    }
    if (count >= kMaxQueueHooks) {
        return false;
    }
    g_queue_hooks[count] = QueueHookEntry{qm, &qm[kEnqueueSlot], reinterpret_cast<EnqueueFn>(qm[kEnqueueSlot])};
    g_queue_hook_count.store(count + 1u, std::memory_order_release);
    if (!set_slot(&qm[kEnqueueSlot], reinterpret_cast<void*>(&ds_enqueue))) {
        g_queue_hook_count.store(count, std::memory_order_release);
        g_queue_hooks[count] = {};
        return false;
    }
    return true;
}

HRESULT ds_open_file(void* factory, const wchar_t* path, const GUID* iid, void** obj) noexcept {
    const Inside inside;
    const HRESULT hr = seh_call_open_file(g_open_file.load(std::memory_order_acquire), factory, path, iid, obj);
    void* opened = nullptr;
    if (FAILED(hr) || obj == nullptr || !seh_read_ptr(&opened, obj)) {
        return hr;
    }
    try {
        wchar_t copied[kMaxPathChars]{};
        const bool named = path != nullptr && seh_copy_path(copied, kMaxPathChars, path);
        DsFile file;
        if (named) {
            file.path = full_path(copied);
            file.stock = file.path;
            file.stamped = g_have_ranges.load(std::memory_order_acquire) && stock_stamp(file.path, file.stamp);
        }
        const std::unique_lock lock(g_ds_files_mx);
        if (!named) {
            g_ds_files.erase(opened);
        } else if (g_ds_files.size() < kMaxDsFiles || g_ds_files.find(opened) != g_ds_files.end()) {
            g_ds_files.insert_or_assign(opened, std::move(file));
        } else {
            g_ds_files.erase(opened);
            log_once("ds-files", {}, "[vise-vfs] byte ranges: more than 65536 DirectStorage files opened; files "
                                     "opened from now on are read stock");
        }
        g_ds_file_count.store(g_ds_files.size(), std::memory_order_release);
    } catch (...) {
    }
    return hr;
}

// The title file a DirectStorage file reads under the ranges of `generation`, the
// path its stock bytes are read from and the stamp of the file there, or nullptr.
const br::TitleFile* ranged_ds_file(const void* opened, const br::Snapshot& snap, std::uint64_t generation,
                                    std::wstring& path, StockStamp& stamp) {
    DsFile copy;
    {
        const std::shared_lock lock(g_ds_files_mx);
        const auto it = g_ds_files.find(opened);
        if (it == g_ds_files.end()) {
            return nullptr;
        }
        if (it->second.generation == generation) {
            if (it->second.key.empty()) {
                return nullptr;
            }
            path = it->second.stock;
            stamp = it->second.stamp;
            return snap.find_key(it->second.key);
        }
        copy = it->second;
    }
    const br::TitleFile* tf = snap.match_open_path(copy.path);
    if (tf != nullptr && copy.stamped && !br::stock_path_holds(copy.path, copy.stock, *tf)) {
        tf = nullptr;
    }
    if (tf != nullptr && !copy.stamped) {
        copy.stock = br::stock_read_path(copy.path, *tf, path_missing);
        copy.stamped = stock_stamp(copy.stock, copy.stamp);
        if (!copy.stamped) {
            log_once("ds-stamp", tf->key,
                     "[vise-vfs] byte ranges: could not tell which file " + narrow(copy.path.c_str()) +
                         " is; DirectStorage reads of it are stock");
            tf = nullptr;
        } else if (copy.stock != copy.path) {
            log_once("ds-fallback", tf->key,
                     "[vise-vfs] byte ranges: Windows finds nothing at " + narrow(copy.path.c_str()) +
                         "; its stock bytes are read from " + narrow(copy.stock.c_str()));
        }
    }
    if (tf != nullptr) {
        log_once("ds-open", tf->key,
                 "[vise-vfs] byte ranges: serving " + tf->rel + " to DirectStorage reads of " +
                     narrow(copy.path.c_str()));
    }
    {
        const std::unique_lock lock(g_ds_files_mx);
        if (const auto it = g_ds_files.find(opened); it != g_ds_files.end() && it->second.path == copy.path) {
            it->second.generation = generation;
            it->second.key = tf != nullptr ? tf->key : std::string{};
            if (!it->second.stamped && copy.stamped) {
                it->second.stamp = copy.stamp;
                it->second.stock = copy.stock;
                it->second.stamped = true;
            }
            copy.stamp = it->second.stamp;
            copy.stock = it->second.stock;
        }
    }
    path = std::move(copy.stock);
    stamp = copy.stamp;
    return tf;
}

HRESULT ds_create_queue(void* factory, const DsQueueDesc* desc, const GUID* iid, void** out_queue) noexcept {
    const Inside inside;
    const HRESULT hr = seh_call_create_queue(g_create_queue.load(std::memory_order_acquire), factory, desc, iid,
                                             out_queue);
    void* queue = nullptr;
    void* vtable = nullptr;
    if (SUCCEEDED(hr) && out_queue != nullptr && seh_read_ptr(&queue, out_queue) &&
        seh_read_ptr(&vtable, static_cast<void* const*>(queue))) {
        std::lock_guard lock(g_ds_mx);
        if (g_ds_hooks.load(std::memory_order_acquire)) {
            (void)hook_queue_vtable_locked(static_cast<void**>(vtable));
        }
    }
    return hr;
}

// The stock window of the file at `path` (DsFile::stock), with the ranges over it,
// kept for the process lifetime; nullptr when it cannot be read, the file is not the
// size the title file had at load, the file at the path is no longer the one `stamp`
// was taken of, or the budget is spent.
const std::uint8_t* served_window(const std::wstring& path, const StockStamp& stamp, const br::TitleFile& tf,
                                  std::uint64_t at, std::uint32_t size) {
    if (stamp[kStampSize] != tf.size) {
        log_once("stock-size", tf.key,
                 "[vise-vfs] byte ranges: " + narrow(path.c_str()) + " is not the size " + tf.rel +
                     " had when the ranges were loaded; DirectStorage reads of it are stock");
        return nullptr;
    }
    ServedKey key{path, stamp, at, size, tf.ranges.window_digest(at, size)};
    const auto refuse = [&]() -> const std::uint8_t* {
        log_once("stock-read", tf.key,
                 "[vise-vfs] byte ranges: could not read stock bytes of " + narrow(path.c_str()) +
                     ", or the file there changed since it was first checked; "
                     "DirectStorage reads of it are stock");
        return nullptr;
    };
    std::lock_guard lock(g_served_mx);
    if (const auto it = g_served.find(key); it != g_served.end()) {
        // The same check as read_stock_window(). The buffer stays: the queue may still read it.
        StockStamp now{};
        return stock_stamp(path, now) && now == stamp ? it->second->data() : refuse();
    }
    if (g_ds_bytes.load(std::memory_order_relaxed) + size > kMaxServedBytes) {
        log_once("budget", tf.key,
                 "[vise-vfs] byte ranges: 256 MiB of DirectStorage answers kept; further reads of " + tf.rel +
                     " are stock");
        return nullptr;
    }
    auto buffer = std::make_unique<std::vector<std::uint8_t>>(size);
    if (!read_stock_window(path, stamp, at, *buffer)) {
        return refuse();
    }
    tf.ranges.splice(at, *buffer);
    const std::uint8_t* const data = buffer->data();
    g_served.emplace(std::move(key), std::move(buffer));
    g_ds_bytes.fetch_add(size, std::memory_order_relaxed);
    return data;
}

void ds_enqueue(void* queue, const DsRequest* r) noexcept {
    const Inside inside;
    const EnqueueFn original = find_original_enqueue(queue);
    DsRequest req{};
    if (g_ds_file_count.load(std::memory_order_acquire) == 0u || !g_have_ranges.load(std::memory_order_acquire) ||
        !seh_copy_request(&req, r) || req.source == nullptr || (req.options & kMemorySourceFlag) != 0u ||
        req.source_size == 0u) {
        seh_call_enqueue(original, queue, r);
        return;
    }
    bool served = false;
    try {
        std::uint64_t generation = 0u;
        const auto snap = snapshot(&generation);
        std::wstring path;
        StockStamp stamp{};
        const br::TitleFile* const tf = snap ? ranged_ds_file(req.source, *snap, generation, path, stamp) : nullptr;
        if (tf != nullptr && tf->ranges.touches(req.offset, req.source_size)) {
            const bool zlib = (req.options & kZlibFlag) != 0u;
            if (!br::ds_request_servable(zlib, req.source_size, req.destination_size)) {
                log_once("ds-compressed", tf->key,
                         "[vise-vfs] byte ranges: a DirectStorage read of " + tf->rel +
                             " that covers a range is packed in an unknown way; such reads are not changed");
            } else if (const std::uint8_t* const bytes = served_window(path, stamp, *tf, req.offset, req.source_size)) {
                DsRequest mine = req;
                mine.options = req.options | kMemorySourceFlag;
                mine.source = bytes;
                mine.offset = 0u;
                if (!zlib) {
                    mine.intermediate_size = 0u;
                }
                served = true;
                seh_call_enqueue(original, queue, &mine);
                if (g_ds_reads.fetch_add(1u, std::memory_order_relaxed) == 0u) {
                    log_line("[vise-vfs] byte ranges: first DirectStorage read of " + tf->rel + " served (offset " +
                             std::to_string(req.offset) + ", " + std::to_string(req.source_size) + " bytes)");
                }
            }
        }
    } catch (...) {
    }
    if (!served) {
        seh_call_enqueue(original, queue, r);
    }
}

std::string hook_factory_locked(void* factory) {
    if (!readable(factory, sizeof(void*), false)) {
        return "DirectStorage did not hand out its factory";
    }
    auto** const fm = *static_cast<void***>(factory);
    if (!readable(fm, sizeof(void*) * (kCreateQueueSlot + 1), false) || !readable(fm[kOpenFileSlot], 1, true) ||
        !readable(fm[kCreateQueueSlot], 1, true)) {
        return "DirectStorage's factory looks different";
    }
    auto* const orig_create_queue = fm[kCreateQueueSlot] == reinterpret_cast<void*>(&ds_create_queue)
                                        ? g_create_queue.load(std::memory_order_acquire)
                                        : reinterpret_cast<CreateQueueFn>(fm[kCreateQueueSlot]);
    auto* const orig_open_file = fm[kOpenFileSlot] == reinterpret_cast<void*>(&ds_open_file)
                                     ? g_open_file.load(std::memory_order_acquire)
                                     : reinterpret_cast<OpenFileFn>(fm[kOpenFileSlot]);
    const DsQueueDesc desc{0, 16, 0, "vise-vfs", 1};
    void* queue = nullptr;
    if (FAILED(seh_call_create_queue(orig_create_queue, factory, &desc, nullptr, &queue)) ||
        !readable(queue, sizeof(void*), false)) {
        return "DirectStorage did not make a queue";
    }
    if (!hook_queue_vtable_locked(*static_cast<void***>(queue))) {
        return "cannot change DirectStorage's queue method";
    }
    // CreateQueue and Enqueue before OpenFile, so no ranged file can enqueue unhooked.
    g_create_queue.store(orig_create_queue, std::memory_order_release);
    if (fm[kCreateQueueSlot] != reinterpret_cast<void*>(&ds_create_queue)) {
        if (!set_slot(&fm[kCreateQueueSlot], reinterpret_cast<void*>(&ds_create_queue))) {
            return "cannot change DirectStorage's queue-create method";
        }
        g_create_queue_slot = &fm[kCreateQueueSlot];
    }
    g_open_file.store(orig_open_file, std::memory_order_release);
    if (fm[kOpenFileSlot] != reinterpret_cast<void*>(&ds_open_file)) {
        if (!set_slot(&fm[kOpenFileSlot], reinterpret_cast<void*>(&ds_open_file))) {
            if (g_create_queue_slot != nullptr) {
                set_slot(g_create_queue_slot, reinterpret_cast<void*>(orig_create_queue));
                g_create_queue_slot = nullptr;
            }
            return "cannot change DirectStorage's file method";
        }
        g_open_file_slot = &fm[kOpenFileSlot];
    }
    g_ds_hooks.store(true, std::memory_order_release);
    return {};
}

void remove_ds_locked() noexcept {
    const std::size_t qcount = g_queue_hook_count.load(std::memory_order_acquire);
    for (std::size_t i = 0; i < qcount && i < kMaxQueueHooks; ++i) {
        if (g_queue_hooks[i].slot != nullptr && readable(g_queue_hooks[i].slot, sizeof(void*), false) &&
            *g_queue_hooks[i].slot == reinterpret_cast<void*>(&ds_enqueue)) {
            set_slot(g_queue_hooks[i].slot, reinterpret_cast<void*>(g_queue_hooks[i].original));
        }
    }
    // The entries stay: a call that loaded ds_enqueue before the restore still needs its original.
    if (g_open_file_slot != nullptr && *g_open_file_slot == reinterpret_cast<void*>(&ds_open_file)) {
        set_slot(g_open_file_slot, reinterpret_cast<void*>(g_open_file.load(std::memory_order_acquire)));
    }
    if (g_create_queue_slot != nullptr && *g_create_queue_slot == reinterpret_cast<void*>(&ds_create_queue)) {
        set_slot(g_create_queue_slot, reinterpret_cast<void*>(g_create_queue.load(std::memory_order_acquire)));
    }
    g_open_file_slot = nullptr;
    g_create_queue_slot = nullptr;
    g_ds_hooks.store(false, std::memory_order_release);
}

#endif  // VISE_RANGE_READS_WIN64

}  // namespace

void set_ranges(std::shared_ptr<const byte_ranges::Snapshot> snap) noexcept {
    const bool have = snap && !snap->empty();
    {
        std::lock_guard lock(g_snapshot_mx);
        g_snapshot = std::move(snap);
        g_generation.fetch_add(1u, std::memory_order_relaxed);
    }
    g_have_ranges.store(have, std::memory_order_release);
}

void set_log(LogFn log, void* user) noexcept {
    g_log_user.store(user, std::memory_order_release);
    g_log.store(log, std::memory_order_release);
}

std::string install_file_hooks(std::uintptr_t title_base) {
#if VISE_RANGE_READS_WIN64
    if (title_base == 0u) {
        return "no matched game image";
    }
    if (!pin_self()) {
        return "could not keep vise-vfs loaded";
    }
    std::lock_guard lock(g_install_mx);
    std::string result;
    const auto add = [&result](const wchar_t* name, const std::string& why) {
        if (!why.empty()) {
            result += (result.empty() ? "" : "; ") + (name == nullptr ? std::string("title image") : narrow(name)) +
                      ": " + why;
        }
    };
    g_modules[0].module = reinterpret_cast<HMODULE>(title_base);
    for (std::size_t i = 1u; i < kModules; ++i) {
        g_modules[i].module = GetModuleHandleW(kRunnerModules[i]);
    }
    add(kRunnerModules[0], install_module<0>());
    add(kRunnerModules[1], install_module<1>());
    add(kRunnerModules[2], install_module<2>());
    add(kRunnerModules[3], install_module<3>());
    add(kRunnerModules[4], install_module<4>());
    add(kRunnerModules[5], install_module<5>());
    g_file_hooks.store(g_modules[0].installed || g_modules[1].installed || g_modules[2].installed ||
                           g_modules[3].installed || g_modules[4].installed ||
                           g_modules[5].installed,
                       std::memory_order_release);
    return result;
#else
    (void)title_base;
    return "Win64 only";
#endif
}

std::string install_ds_hooks(std::uintptr_t title_base) {
#if VISE_RANGE_READS_WIN64
    if (title_base == 0u) {
        return "no matched game image";
    }
    if (g_ds_hooks.load(std::memory_order_acquire)) {
        return {};
    }
    if (!pin_self()) {
        return "could not keep vise-vfs loaded";
    }
    void** const iat = reinterpret_cast<void**>(title_base + kGetFactoryIatRva);
    void* fn = nullptr;
    if (!readable(iat, sizeof(void*), false) || !seh_read_ptr(&fn, iat) || !readable(fn, 1, true)) {
        return "the game's DirectStorage import is not bound yet";
    }
    void* factory = nullptr;
    if (FAILED(seh_call_get_factory(reinterpret_cast<GetFactoryFn>(fn), &kFactoryIid, &factory)) ||
        factory == nullptr) {
        return "DirectStorage did not hand out its factory";
    }
    std::lock_guard lock(g_ds_mx);
    if (g_ds_hooks.load(std::memory_order_acquire)) {
        return {};
    }
    return hook_factory_locked(factory);
#else
    (void)title_base;
    return "Win64 only";
#endif
}

bool file_hooks_installed() noexcept {
#if VISE_RANGE_READS_WIN64
    return g_file_hooks.load(std::memory_order_acquire);
#else
    return false;
#endif
}

bool ds_hooks_installed() noexcept {
#if VISE_RANGE_READS_WIN64
    return g_ds_hooks.load(std::memory_order_acquire);
#else
    return false;
#endif
}

bool remove() noexcept {
    set_ranges(nullptr);
#if VISE_RANGE_READS_WIN64
    {
        std::lock_guard lock(g_install_mx);
        remove_module<0>();
        remove_module<1>();
        remove_module<2>();
        remove_module<3>();
        remove_module<4>();
        remove_module<5>();
        g_file_hooks.store(false, std::memory_order_release);
    }
    {
        std::lock_guard lock(g_ds_mx);
        remove_ds_locked();
    }
    const ULONGLONG since = GetTickCount64();
    while (g_inside.load(std::memory_order_acquire) > 0 && GetTickCount64() - since < 500u) {
        Sleep(1u);
    }
    {
        const std::unique_lock lock(g_handles_mx);
        g_handles.clear();
        g_handle_count.store(0u, std::memory_order_release);
    }
    {
        const std::unique_lock lock(g_ds_files_mx);
        g_ds_files.clear();
        g_ds_file_count.store(0u, std::memory_order_release);
    }
    return g_inside.load(std::memory_order_acquire) == 0;
#else
    return true;
#endif
}

Stats stats() noexcept {
    return Stats{g_file_reads.load(std::memory_order_relaxed), g_ds_reads.load(std::memory_order_relaxed),
                 g_ds_bytes.load(std::memory_order_relaxed)};
}

}  // namespace vise_vfs::range_reads
