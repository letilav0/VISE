#include <vise/log_writer.hpp>

#include <array>
#include <cstdint>
#include <utility>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <cstdio>
#endif

namespace vise::core {

namespace {
// The open writer, for the first-chance crash handler.
std::atomic<LogWriter*> g_crash_writer{nullptr};
// The core worker step in progress (a static string, set by worker_main).
std::atomic<const char*> g_crash_stage{nullptr};
#if defined(_WIN32)
// Handle returned by AddVectoredExceptionHandler; removed on shutdown/unload.
std::atomic<void*> g_crash_veh{nullptr};
#endif
} // namespace

LogWriter::~LogWriter()
{
    close();
}

bool LogWriter::open(const std::filesystem::path& path)
{
    close();
    try {
        stream_.open(path, std::ios::out | std::ios::trunc | std::ios::binary);
        if (!stream_.is_open())
            return false;
        // The crash handler appends through a handle of its own, so this stream
        // has to write at the end as well or it overwrites the crash line.
        stream_.close();
        stream_.open(path, std::ios::out | std::ios::app | std::ios::binary);
        if (!stream_.is_open())
            return false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pending_.clear();
            queued_ = 0;
            written_ = 0;
            open_ = true;
            running_ = true;
        }
#if defined(_WIN32)
        // A second, append-only handle for the crash handler: it cannot use the
        // writer thread's stream while a crash is in flight.
        crash_handle_ = CreateFileW(path.c_str(), FILE_APPEND_DATA,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                    OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (crash_handle_ == INVALID_HANDLE_VALUE)
            crash_handle_ = nullptr;
#endif
        g_crash_writer.store(this, std::memory_order_release);
        thread_ = std::thread(&LogWriter::run, this);
        return true;
    } catch (...) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            open_ = false;
            running_ = false;
        }
        LogWriter* expected = this;
        g_crash_writer.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
#if defined(_WIN32)
        if (crash_handle_ != nullptr) {
            CloseHandle(static_cast<HANDLE>(crash_handle_));
            crash_handle_ = nullptr;
        }
#endif
        try {
            stream_.close();
        } catch (...) {
        }
        return false;
    }
}

bool LogWriter::open_with_fallbacks(const std::vector<std::filesystem::path>& candidates,
                                    std::filesystem::path* opened_path)
{
    if (opened_path)
        opened_path->clear();
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        try {
            const auto& candidate = candidates[i];
            if (candidate.empty())
                continue;
            if (i > 0u) {
                std::error_code ec;
                const auto parent = candidate.parent_path();
                if (!parent.empty())
                    std::filesystem::create_directories(parent, ec);
            }
            if (open(candidate)) {
                if (opened_path)
                    *opened_path = candidate;
                return true;
            }
        } catch (...) {
            continue;
        }
    }
    return false;
}

void LogWriter::close() noexcept
{
    std::thread writer;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // The writer drains what is queued before it stops (see run()).
        open_ = false;
        writer = std::move(thread_);
    }
    wake_.notify_all();
    if (writer.joinable()) {
        if (writer.get_id() == std::this_thread::get_id()) {
            writer.detach();
        } else {
            writer.join();
        }
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        running_ = false;
        pending_.clear();
    }
    landed_.notify_all();
    LogWriter* expected = this;
    g_crash_writer.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
#if defined(_WIN32)
    if (crash_handle_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(crash_handle_));
        crash_handle_ = nullptr;
    }
#endif
    try {
        if (stream_.is_open()) {
            stream_.flush();
            stream_.close();
        }
    } catch (...) {
    }
}

bool LogWriter::is_open() const noexcept
{
    std::lock_guard<std::mutex> lock(mutex_);
    return open_;
}

bool LogWriter::wait_written(std::unique_lock<std::mutex>& lock, uint64_t seq) noexcept
{
    try {
        return landed_.wait_for(lock, max_wait, [&] { return written_ >= seq || !running_; }) &&
               written_ >= seq;
    } catch (...) {
        return false;
    }
}

void LogWriter::write_line(std::string_view label, std::string_view message, bool urgent) noexcept
{
    try {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!open_)
            return;
        if (pending_.size() >= max_pending_bytes) {
            // Wait for the batch in flight (or max_wait), then append regardless.
            (void)wait_written(lock, queued_);
            if (!open_)
                return;
        }
        pending_.push_back('[');
        pending_.append(label.data(), label.size());
        pending_.append("] ", 2);
        pending_.append(message.data(), message.size());
        pending_.push_back('\n');
        const uint64_t seq = ++queued_;
        wake_.notify_one();
        if (urgent)
            (void)wait_written(lock, seq);
    } catch (...) {
    }
}

bool LogWriter::flush() noexcept
{
    try {
        std::unique_lock<std::mutex> lock(mutex_);
        return wait_written(lock, queued_);
    } catch (...) {
        return false;
    }
}

uint64_t LogWriter::lines_queued() const noexcept
{
    std::lock_guard<std::mutex> lock(mutex_);
    return queued_;
}

uint64_t LogWriter::lines_written() const noexcept
{
    std::lock_guard<std::mutex> lock(mutex_);
    return written_;
}

void LogWriter::run() noexcept
{
    std::string batch;
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        try {
            wake_.wait(lock, [&] { return !open_ || !pending_.empty(); });
        } catch (...) {
            break;
        }
        if (pending_.empty()) {
            if (!open_)
                break;
            continue;
        }
        // pending_ takes batch's emptied buffer, so steady logging reuses two buffers.
        batch.swap(pending_);
        const uint64_t upto = queued_;
        lock.unlock();
        writing_.store(true, std::memory_order_release);
        try {
            stream_.write(batch.data(), static_cast<std::streamsize>(batch.size()));
            stream_.flush();
        } catch (...) {
        }
        writing_.store(false, std::memory_order_release);
        batch.clear();
        lock.lock();
        written_ = upto;
        landed_.notify_all();
    }
    running_ = false;
    lock.unlock();
    landed_.notify_all();
}

bool LogWriter::flush_queued_now(std::string_view crash_line) noexcept
{
#if defined(_WIN32)
    HANDLE handle = static_cast<HANDLE>(crash_handle_);
    if (handle == nullptr)
        return false;
    try {
        // The writer thread may be in the middle of its own write; give it a
        // moment so the crash lines keep their order behind the earlier batch.
        for (int spin = 0; spin < 200 && writing_.load(std::memory_order_acquire); ++spin)
            Sleep(1);
        // try_lock: a crash inside write_line itself would otherwise deadlock
        // on the queue's own lock.
        if (!mutex_.try_lock())
            return false;
        std::string out;
        const uint64_t upto = queued_;
        out.swap(pending_);
        mutex_.unlock();
        if (!crash_line.empty()) {
            out += "[ERROR] ";
            out.append(crash_line.data(), crash_line.size());
            out.push_back('\n');
        }
        if (out.empty())
            return true;
        DWORD written = 0;
        const bool landed =
            WriteFile(handle, out.data(), static_cast<DWORD>(out.size()), &written, nullptr) != 0 &&
            static_cast<std::size_t>(written) == out.size();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (written_ < upto)
                written_ = upto;
        }
        landed_.notify_all();
        return landed;
    } catch (...) {
    }
    return false;
#else
    (void)crash_line;
    return false;
#endif
}

#if defined(_WIN32)
namespace {

bool crash_code_wants_flush(DWORD code) noexcept
{
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:
    case EXCEPTION_IN_PAGE_ERROR:
    case EXCEPTION_ILLEGAL_INSTRUCTION:
    case EXCEPTION_PRIV_INSTRUCTION:
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
    case EXCEPTION_INT_OVERFLOW:
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
    case EXCEPTION_DATATYPE_MISALIGNMENT:
    case EXCEPTION_FLT_DIVIDE_BY_ZERO:
    case EXCEPTION_FLT_OVERFLOW:
    case EXCEPTION_FLT_UNDERFLOW:
    case EXCEPTION_FLT_INVALID_OPERATION:
    case EXCEPTION_STACK_OVERFLOW:
    case EXCEPTION_NONCONTINUABLE_EXCEPTION:
    case 0xC0000374u: // STATUS_HEAP_CORRUPTION
    case 0xC0000409u: // STATUS_STACK_BUFFER_OVERRUN
        return true;
    default:
        return false;
    }
}

// One line, in a stack buffer: the crash handler must not depend on the heap.
std::size_t describe_crash(EXCEPTION_POINTERS* info, char* out, std::size_t size) noexcept
{
    if (info == nullptr || info->ExceptionRecord == nullptr || size == 0u)
        return 0u;
    const EXCEPTION_RECORD* record = info->ExceptionRecord;
    const auto ip = reinterpret_cast<uintptr_t>(record->ExceptionAddress);
    int n = std::snprintf(out, size, "vise_core: unhandled exception 0x%08lX at 0x%llX",
                          static_cast<unsigned long>(record->ExceptionCode),
                          static_cast<unsigned long long>(ip));
    if (n <= 0)
        return 0u;
    std::size_t used = static_cast<std::size_t>(n) < size ? static_cast<std::size_t>(n) : size - 1u;
    HMODULE module = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(ip), &module) != 0 &&
        module != nullptr) {
        wchar_t path[MAX_PATH]{};
        const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
        if (length > 0u) {
            const wchar_t* name = path;
            for (DWORD i = 0; i < length; ++i) {
                if (path[i] == L'\\')
                    name = path + i + 1;
            }
            char utf8[MAX_PATH * 3]{};
            const int converted = WideCharToMultiByte(CP_UTF8, 0, name, -1, utf8,
                                                      static_cast<int>(sizeof utf8), nullptr, nullptr);
            if (converted > 1) {
                const int added = std::snprintf(
                    out + used, size - used, " (%s+0x%llX)", utf8,
                    static_cast<unsigned long long>(ip - reinterpret_cast<uintptr_t>(module)));
                if (added > 0)
                    used = used + static_cast<std::size_t>(added) < size
                               ? used + static_cast<std::size_t>(added)
                               : size - 1u;
            }
        }
    }
    if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2u) {
        const int added = std::snprintf(
            out + used, size - used, " %s 0x%llX",
            record->ExceptionInformation[0] != 0 ? "writing" : "reading",
            static_cast<unsigned long long>(record->ExceptionInformation[1]));
        if (added > 0)
            used = used + static_cast<std::size_t>(added) < size
                       ? used + static_cast<std::size_t>(added)
                       : size - 1u;
    }
    if (const char* stage = g_crash_stage.load(std::memory_order_acquire); stage != nullptr) {
        const int added = std::snprintf(out + used, size - used, " [stage: %s]", stage);
        if (added > 0)
            used = used + static_cast<std::size_t>(added) < size
                       ? used + static_cast<std::size_t>(added)
                       : size - 1u;
    }
    return used;
}

// The handler runs before all others and also sees the faults that they handle:
// some runners execute console instructions by catching the illegal instruction,
// more than a thousand times a second, and guarded reads fault on purpose. A
// synchronous write for each of them stalls the game, so a fault that keeps
// happening at an address is reported once, and again after a quiet time.
constexpr std::uint64_t fault_quiet_ms = 10'000;

struct SeenFault {
    std::atomic<std::uint64_t> fault{0};
    std::atomic<std::uint64_t> seen_at{0};
};
constinit std::array<SeenFault, 256> g_seen_faults{};

// The entry of a fault that has to be reported, or null if it was a moment ago.
SeenFault* claim_report(const EXCEPTION_RECORD& record, std::uint64_t& claimed_at) noexcept
{
    const std::uint64_t now = GetTickCount64();
    const std::uint64_t fault = (static_cast<std::uint64_t>(record.ExceptionCode) << 48u) ^
                                reinterpret_cast<uintptr_t>(record.ExceptionAddress);
    const auto was_quiet = [now](std::uint64_t seen_at) { return seen_at == 0u || seen_at + fault_quiet_ms <= now; };
    for (SeenFault& entry : g_seen_faults) {
        std::uint64_t known = entry.fault.load(std::memory_order_relaxed);
        if (known == 0u && entry.fault.compare_exchange_strong(known, fault, std::memory_order_relaxed))
            known = fault;
        // Of several threads with the same fault, only one gets the old time.
        if (known == fault) {
            if (!was_quiet(entry.seen_at.exchange(now, std::memory_order_relaxed)))
                return nullptr;
            claimed_at = now;
            return &entry;
        }
    }
    // The table is full, so one that has been quiet makes room.
    for (SeenFault& entry : g_seen_faults) {
        std::uint64_t seen_at = entry.seen_at.load(std::memory_order_relaxed);
        if (was_quiet(seen_at) && entry.seen_at.compare_exchange_strong(seen_at, now, std::memory_order_relaxed)) {
            entry.fault.store(fault, std::memory_order_relaxed);
            claimed_at = now;
            return &entry;
        }
    }
    return nullptr;
}

LONG CALLBACK crash_vectored_handler(EXCEPTION_POINTERS* info) noexcept
{
    try {
        if (info != nullptr && info->ExceptionRecord != nullptr &&
            crash_code_wants_flush(info->ExceptionRecord->ExceptionCode)) {
            std::uint64_t claimed_at = 0u;
            if (SeenFault* const entry = claim_report(*info->ExceptionRecord, claimed_at)) {
                char line[512]{};
                const std::size_t length = describe_crash(info, line, sizeof line);
                LogWriter* const writer = g_crash_writer.load(std::memory_order_acquire);
                if (writer == nullptr || !writer->flush_queued_now(std::string_view(line, length))) {
                    std::uint64_t expected = claimed_at;
                    (void)entry->seen_at.compare_exchange_strong(expected, 0u, std::memory_order_relaxed);
                }
            }
        }
    } catch (...) {
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

} // namespace
#endif

void LogWriter::install_crash_flush() noexcept
{
#if defined(_WIN32)
    if (g_crash_veh.load(std::memory_order_acquire) != nullptr)
        return;
    void* const handle = AddVectoredExceptionHandler(1, &crash_vectored_handler);
    if (handle == nullptr)
        return;
    void* expected = nullptr;
    if (!g_crash_veh.compare_exchange_strong(expected, handle, std::memory_order_acq_rel))
        (void)RemoveVectoredExceptionHandler(handle);
#endif
}

void LogWriter::uninstall_crash_flush() noexcept
{
#if defined(_WIN32)
    if (void* const handle = g_crash_veh.exchange(nullptr, std::memory_order_acq_rel))
        (void)RemoveVectoredExceptionHandler(handle);
#endif
}

void LogWriter::set_crash_stage(const char* stage) noexcept
{
    const char* previous = g_crash_stage.exchange(stage, std::memory_order_acq_rel);
    if (previous == stage)
        return;
    // The stage is written to the log as well: a startup that never crashes
    // still shows how far the worker got, and a crash line names the step
    // that never logged anything (see describe_crash).
    if (LogWriter* writer = g_crash_writer.load(std::memory_order_acquire); writer != nullptr)
        writer->write_line("STAGE", stage != nullptr ? stage : "-", false);
}

const char* LogWriter::crash_stage() noexcept
{
    return g_crash_stage.load(std::memory_order_acquire);
}

} // namespace vise::core
