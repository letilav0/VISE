#include "hook_memory.hpp"

#if VISE_NEAR_HOOK_WIN64

#include <algorithm>
#include <iterator>

namespace vise::core::hook_memory {

namespace {

// The core and the VFS ASI can patch concurrently. They must acquire the same
// process-specific mutex before either suspends threads.
HANDLE open_patch_lock(DWORD pid) noexcept
{
    wchar_t name[] = L"Local\\VISE.HookPatch.00000000";
    constexpr wchar_t hex[] = L"0123456789ABCDEF";
    for (std::size_t i = std::size(name) - 2u; pid != 0u; --i, pid >>= 4u)
        name[i] = hex[pid & 0xFu];
    return CreateMutexW(nullptr, FALSE, name);
}

// How long a patch waits for another one to finish. A pass waits for every
// thread's suspension to take effect, which on a busy machine or with a
// game's hundreds of threads can take longer than 100 ms, and the waiting
// thread is suspended by that pass too, so a short wait runs out before it
// can take its turn. Still bounded: a pass that never ends fails the patch instead of
// stalling the thread that asked for it.
constexpr DWORD patch_lock_wait_ms = 2000u;

using NextThreadFn = LONG(NTAPI*)(HANDLE process, HANDLE thread, ACCESS_MASK access, ULONG attributes,
                                  ULONG flags, HANDLE* next);
using QueryThreadFn = LONG(NTAPI*)(HANDLE thread, ULONG what, void* out, ULONG size, ULONG* needed);
constexpr LONG status_no_more_entries = static_cast<LONG>(0x8000001Au);

template <typename Fn>
Fn ntdll_fn(const char* name) noexcept
{
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll != nullptr ? reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(ntdll, name)))
                            : nullptr;
}

QueryThreadFn query_thread_fn() noexcept
{
    static const QueryThreadFn fn = ntdll_fn<QueryThreadFn>("NtQueryInformationThread");
    return fn;
}

// NtSuspendThread, for its status: SuspendThread maps a terminating thread and a
// handle without the right to suspend to the same ERROR_ACCESS_DENIED.
using SuspendThreadFn = LONG(NTAPI*)(HANDLE thread, ULONG* previous_count);
constexpr LONG status_thread_is_terminating = static_cast<LONG>(0xC000004Bu);
// How long a patch waits for a terminating thread to be gone. A thread that has
// started to exit is gone within a scheduler tick or two; the bound keeps a
// thread that never finishes from stalling the patch (which then fails).
constexpr DWORD terminating_thread_wait_ms = 1000u;

SuspendThreadFn suspend_thread_fn() noexcept
{
    static const SuspendThreadFn fn = ntdll_fn<SuspendThreadFn>("NtSuspendThread");
    return fn;
}

// Under Wine a thread is listed before it runs: it has no TEB until then, and
// GetThreadContext waits for it to start. When the thread creating it is
// suspended here, that never happens. It has run none of the game's code and
// stays suspended from its first instruction on, so its place needs no look.
bool not_started(HANDLE thread) noexcept
{
    struct BasicInformation {
        LONG_PTR exit_status;
        void* teb;
        ULONG_PTR rest[4];
    } info{};
    const QueryThreadFn query = query_thread_fn();
    return query != nullptr &&
           query(thread, 0u, &info, static_cast<ULONG>(sizeof(info)), nullptr) >= 0 && info.teb == nullptr;
}

} // namespace

// While the game boots, threads start and end so fast that one pass can miss.
// A plugin asks for its hook only once, so keep trying before giving up.
constexpr ULONGLONG suspend_retry_ms = 1000u;

// false: a thread could not be listed or suspended; none is left suspended.
bool OtherThreadsSuspended::suspend() noexcept
{
    const ULONGLONG start = GetTickCount64();
    while (!suspend_once()) {
        if (GetTickCount64() - start >= suspend_retry_ms)
            return false;
        Sleep(5);
    }
    return true;
}

bool OtherThreadsSuspended::suspend_once() noexcept
{
    const DWORD pid = GetCurrentProcessId();
    const DWORD self = GetCurrentThreadId();
    lock_ = open_patch_lock(pid);
    if (lock_ == nullptr)
        return false;
    const DWORD wait = WaitForSingleObject(lock_, patch_lock_wait_ms);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
        (void)CloseHandle(lock_);
        lock_ = nullptr;
        return false;
    }

    // Looked up before any thread is suspended: the lookup takes the loader's lock.
    const auto next_thread = ntdll_fn<NextThreadFn>("NtGetNextThread");
    (void)query_thread_fn();
    (void)suspend_thread_fn();

    // Suspends the thread unless it is this one or already dealt with.
    const auto take = [&](DWORD id) noexcept {
        if (id == 0u)
            return false;
        if (id == self)
            return true;
        const auto end = threads_.begin() + static_cast<std::ptrdiff_t>(count_);
        if (std::find_if(threads_.begin(), end,
                         [&](const SuspendedThread& thread) { return thread.id == id; }) != end)
            return true;
        const auto skip_end = skipped_ids_.begin() + static_cast<std::ptrdiff_t>(skipped_count_);
        if (std::find(skipped_ids_.begin(), skip_end, id) != skip_end)
            return true;
        return count_ < threads_.size() && suspend_one(pid, id);
    };

    // Walk the threads with NtGetNextThread, not a Toolhelp snapshot. A thread
    // suspended here may hold a lock that making or reading a snapshot needs
    // (under Wine: the heap's), and the wait for it would never end.
    // Repeat the walk after suspensions take effect to include threads
    // created by game threads during the one before.
    for (int pass = 0; next_thread != nullptr && pass < 8; ++pass) {
        const std::size_t previous_count = count_;
        bool listed = true;
        HANDLE at = nullptr;
        while (listed) {
            HANDLE next = nullptr;
            const LONG status =
                next_thread(GetCurrentProcess(), at, THREAD_QUERY_LIMITED_INFORMATION, 0, 0, &next);
            if (at != nullptr)
                (void)CloseHandle(at);
            at = nullptr;
            if (status < 0) {
                listed = status == status_no_more_entries;
                break;
            }
            at = next;
            listed = take(GetThreadId(at));
        }
        if (at != nullptr)
            (void)CloseHandle(at);
        if (!listed)
            break;
        if (count_ == previous_count)
            return true;
    }

    resume();
    return false;
}

// Whether a suspended thread's next instruction lies in (lo, hi): inside
// the bytes about to change, past their first. GetThreadContext also waits
// for the suspension to take effect. A thread whose place can't be read
// counts as inside, unless it has exited.
bool OtherThreadsSuspended::any_inside(std::uintptr_t lo, std::uintptr_t hi) const noexcept
{
    for (std::size_t i = 0; i < count_; ++i) {
        if (not_started(threads_[i].handle))
            continue;
        CONTEXT context{};
        context.ContextFlags = CONTEXT_CONTROL;
        if (!GetThreadContext(threads_[i].handle, &context)) {
            if (WaitForSingleObject(threads_[i].handle, 0) == WAIT_OBJECT_0)
                continue;
            return true;
        }
        const auto rip = static_cast<std::uintptr_t>(context.Rip);
        if (rip > lo && rip < hi)
            return true;
    }
    return false;
}

void OtherThreadsSuspended::resume() noexcept
{
    for (std::size_t i = 0; i < count_; ++i) {
        (void)ResumeThread(threads_[i].handle);
        (void)CloseHandle(threads_[i].handle);
    }
    count_ = 0;
    skipped_count_ = 0;
    if (lock_ != nullptr) {
        (void)ReleaseMutex(lock_);
        (void)CloseHandle(lock_);
        lock_ = nullptr;
    }
}

// Suspends one of this process's threads and records it. True also when
// the thread has exited, or is exiting, since the snapshot; false when a
// live thread could not be suspended, so the patch must not go in.
bool OtherThreadsSuspended::suspend_one(DWORD pid, DWORD id) noexcept
{
    HANDLE thread = OpenThread(SYNCHRONIZE | THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                                   THREAD_QUERY_LIMITED_INFORMATION,
                               FALSE, id);
    if (thread == nullptr) {
        const DWORD err = GetLastError();
        if (err == ERROR_INVALID_PARAMETER)
            return true; // no thread has this id now
        if (err == ERROR_ACCESS_DENIED) {
            // Elevated/SYSTEM-injected helper threads (e.g. Windhawk) reject
            // OpenThread from a standard user process; skip them like MinHook.
            if (skipped_count_ < skipped_ids_.size())
                skipped_ids_[skipped_count_++] = id;
            return true;
        }
        return false;
    }
    const DWORD owner = GetProcessIdOfThread(thread);
    if (owner != pid) {
        // Another process's thread reusing the id means ours has exited;
        // 0 means the owner is unknown, so it can't be skipped safely.
        (void)CloseHandle(thread);
        return owner != 0u;
    }
    LONG status = 0;
    bool suspended = false;
    if (const SuspendThreadFn nt_suspend = suspend_thread_fn(); nt_suspend != nullptr) {
        ULONG previous = 0u;
        status = nt_suspend(thread, &previous);
        suspended = status >= 0;
    } else {
        suspended = SuspendThread(thread) != static_cast<DWORD>(-1);
    }
    if (suspended) {
        threads_[count_++] = {id, thread};
        if (not_started(thread))
            return true;
        CONTEXT context{};
        context.ContextFlags = CONTEXT_CONTROL;
        return GetThreadContext(thread, &context) != 0 ||
               WaitForSingleObject(thread, 0) == WAIT_OBJECT_0;
    }
    // STATUS_THREAD_IS_TERMINATING: the thread is on its way out, but its
    // handle is not signaled yet. A thread that ends while a patch lists the
    // threads (such as another thread that has just made its own patch) used to
    // fail that patch. The status alone does not stop the thread: one that
    // TerminateThread aims at runs user code until its exit APC is delivered.
    // So it counts as exited only once its handle is signaled, waited for a
    // bounded time. Any other failure, such as a handle without the right to
    // suspend, still fails the patch at once.
    const DWORD wait = status == status_thread_is_terminating ? terminating_thread_wait_ms : 0u;
    const bool exited = WaitForSingleObject(thread, wait) == WAIT_OBJECT_0;
    (void)CloseHandle(thread);
    return exited;
}

} // namespace vise::core::hook_memory

#endif
