#include <vise/core_config.hpp>
#include <vise/core_runtime.h>
#include <vise/fault_guard.hpp>
#include <vise/inline_hook.hpp>
#include <vise/native_registry.hpp>
#include <vise/offline_core.hpp>
#include <vise/process_scanner.hpp>
#include <vise/profile.hpp>
#include <vise.hpp>
#include <vise_luau.h>

#if defined(VISE_CORE_HAS_DX12_OVERLAY) && VISE_CORE_HAS_DX12_OVERLAY
#  include <vise/dx12_imgui_overlay.hpp>
#endif

#include <offline_plugin_manager.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#if defined(_MSC_VER)
#  include <intrin.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

static_assert(offsetof(vise_core_status_info_t, tick_count) == VISE_CORE_STATUS_INFO_V1_SIZE);
static_assert(sizeof(vise_core_status_info_t) == 40u);
static_assert(vise::core::NativeCallContext::max_native_args == VISE_NATIVE_MAX_ARGS);
static_assert(VISE_NATIVE_MAX_ARGS == 32u);

namespace {

HMODULE g_core_module = nullptr;

std::atomic<int32_t> g_state{VISE_CORE_STOPPED};
std::atomic<uint32_t> g_loaded_plugins{0u};
std::atomic<uint32_t> g_failed_plugins{0u};
std::atomic<uint64_t> g_matched_image_base{0u};
std::atomic<uint64_t> g_tick_count{0u};
std::atomic<uint32_t> g_luau_watch_active{0u};

struct Gta6NativeCallCtx {
    uint64_t* args;
    uint64_t* result;
    int32_t arg_count;
    int32_t reserved;
};

using Gta6NativeHandlerFn = void (*)(Gta6NativeCallCtx*);
using Gta6ScriptInterpFn = void (*)(void*);

std::mutex g_core_dispatch_mutex{};

struct LiveScriptBridge {
    std::atomic<bool> active{false};
    std::atomic<uint32_t> in_dispatch{0u};
    std::atomic_flag dispatch_lock = ATOMIC_FLAG_INIT;
    std::atomic<void*> original_interp{nullptr};
    vise::offline::Core* core = nullptr;
    std::chrono::steady_clock::duration tick_interval{};
    std::chrono::steady_clock::time_point last_tick{};
    std::chrono::steady_clock::time_point next_tick{};
    std::atomic<uint64_t> total_ticks{0u};
    bool initialized_clock = false;
};

LiveScriptBridge g_script_bridge{};

struct ReadTitleTlsContext {
    uint32_t thread_id = 0xFFFFFFFFu;
};

void read_title_tls_thunk(void* user)
{
    auto& ctx = *static_cast<ReadTitleTlsContext*>(user);
#if defined(_WIN64) && defined(_MSC_VER)
    const auto* tls_array = reinterpret_cast<const uintptr_t*>(__readgsqword(0x58u));
    if (!tls_array)
        return;
    const uintptr_t slot0 = tls_array[0];
    if (slot0 == 0u)
        return;
    uint32_t tid = 0xFFFFFFFFu;
    std::memcpy(&tid, reinterpret_cast<const void*>(slot0 + 0x1454u), sizeof(tid));
    ctx.thread_id = tid;
#else
    (void)ctx;
#endif
}

bool has_valid_title_thread_tls() noexcept
{
    ReadTitleTlsContext ctx{};
    const auto report = vise::core::invoke_guarded(read_title_tls_thunk, &ctx);
    return !report.faulted && ctx.thread_id != 0xFFFFFFFFu;
}

bool extract_gta6_native_hash_from_stub(const uint8_t* entry,
                                        const uint8_t* image_begin,
                                        const uint8_t* image_end,
                                        uint64_t expected_hash,
                                        uint64_t& out_hash) noexcept
{
    if (!entry || !image_begin || !image_end || entry < image_begin || entry >= image_end)
        return false;

    const auto avail = static_cast<std::size_t>(image_end - entry);
    if (avail < 6u)
        return false;

    // Locate `cmp dword ptr [rcx+10h], 0` (83 79 10 00) within the handler prologue.
    const std::size_t cmp_limit = std::min<std::size_t>(avail, 32u);
    std::size_t cmp_pos = 0u;
    bool found_cmp = false;
    for (std::size_t i = 0u; i + 4u <= cmp_limit; ++i) {
        if (entry[i] == 0x83u && entry[i + 1u] == 0x79u &&
            entry[i + 2u] == 0x10u && entry[i + 3u] == 0x00u) {
            cmp_pos = i + 4u;
            found_cmp = true;
            break;
        }
    }
    if (!found_cmp)
        return false;

    // Follow `js short` (78 rel8) or `js near` (0F 88 rel32) to the embedded hash block.
    const std::size_t jmp_limit = std::min<std::size_t>(avail, 48u);
    const auto entry_addr = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(entry));
    uint64_t target_addr = 0u;
    bool found_jmp = false;
    for (std::size_t i = cmp_pos; i < cmp_pos + 12u && i + 2u <= jmp_limit; ++i) {
        if (entry[i] == 0x78u) {
            const auto rel8 = static_cast<int8_t>(entry[i + 1u]);
            target_addr = entry_addr + static_cast<uint64_t>(i + 2u) +
                          static_cast<uint64_t>(static_cast<int64_t>(rel8));
            found_jmp = true;
            break;
        }
        if (i + 6u <= jmp_limit && entry[i] == 0x0Fu && entry[i + 1u] == 0x88u) {
            int32_t rel32 = 0;
            std::memcpy(&rel32, entry + i + 2u, sizeof(rel32));
            target_addr = entry_addr + static_cast<uint64_t>(i + 6u) +
                          static_cast<uint64_t>(static_cast<int64_t>(rel32));
            found_jmp = true;
            break;
        }
    }
    if (!found_jmp)
        return false;

    const auto img_lo = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image_begin));
    const auto img_hi = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image_end));
    if (target_addr < img_lo || target_addr >= img_hi)
        return false;

    const std::size_t hash_block_avail =
        std::min<std::size_t>(static_cast<std::size_t>(img_hi - target_addr), 24u);
    if (hash_block_avail < 10u)
        return false;

    const auto* hash_block =
        reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(target_addr));

    // Match `mov r64, imm64` (48 B8..BF <u64> or 49 B8..BF <u64>).
    for (std::size_t i = 0u; i + 10u <= hash_block_avail; ++i) {
        if ((hash_block[i] == 0x48u || hash_block[i] == 0x49u) &&
            hash_block[i + 1u] >= 0xB8u && hash_block[i + 1u] <= 0xBFu) {
            uint64_t imm = 0u;
            std::memcpy(&imm, hash_block + i + 2u, sizeof(imm));
            if (expected_hash != 0u) {
                if (imm == expected_hash) {
                    out_hash = imm;
                    return true;
                }
            } else if (imm != 0u) {
                out_hash = imm;
                return true;
            }
        }
    }
    return false;
}

struct VerifyNativeHandlerContext {
    const uint8_t* entry = nullptr;
    const uint8_t* image_begin = nullptr;
    const uint8_t* image_end = nullptr;
    uint64_t expected_hash = 0u;
    bool matched = false;
};

void verify_native_handler_thunk(void* user)
{
    auto& ctx = *static_cast<VerifyNativeHandlerContext*>(user);
    uint64_t extracted = 0u;
    ctx.matched = extract_gta6_native_hash_from_stub(
        ctx.entry, ctx.image_begin, ctx.image_end, ctx.expected_hash, extracted);
}

bool verify_gta6_native_handler(const void* handler_addr,
                                uint64_t image_base,
                                uint32_t image_size,
                                uint64_t expected_hash) noexcept
{
    if (!handler_addr || image_base == 0u || image_size == 0u || expected_hash == 0u)
        return false;
    const auto* image_begin =
        reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(image_base));
    VerifyNativeHandlerContext ctx{
        static_cast<const uint8_t*>(handler_addr),
        image_begin,
        image_begin + image_size,
        expected_hash,
        false,
    };
    const auto report = vise::core::invoke_guarded(verify_native_handler_thunk, &ctx);
    return !report.faulted && ctx.matched;
}

struct DiscoveredNativeHandler {
    uint64_t hash = 0u;
    void* handler_addr = nullptr;
};

struct PdataDirectoryContext {
    const uint8_t* image_begin = nullptr;
    uint32_t image_size = 0u;
    uint32_t exception_rva = 0u;
    uint32_t exception_size = 0u;
    bool valid = false;
};

void read_pdata_directory_thunk(void* user)
{
    auto& ctx = *static_cast<PdataDirectoryContext*>(user);
    if (!ctx.image_begin || ctx.image_size < sizeof(IMAGE_DOS_HEADER))
        return;

    IMAGE_DOS_HEADER dos{};
    std::memcpy(&dos, ctx.image_begin, sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0)
        return;

    const auto nt_off = static_cast<uint64_t>(dos.e_lfanew);
    if (nt_off > ctx.image_size || (ctx.image_size - nt_off) < sizeof(IMAGE_NT_HEADERS64))
        return;

    IMAGE_NT_HEADERS64 nt{};
    std::memcpy(&nt, ctx.image_begin + nt_off, sizeof(nt));
    if (nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return;
    }

    constexpr uint32_t min_opt_size =
        static_cast<uint32_t>(offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory) +
                              (IMAGE_DIRECTORY_ENTRY_EXCEPTION + 1u) *
                                  sizeof(IMAGE_DATA_DIRECTORY));
    if (nt.FileHeader.SizeOfOptionalHeader < min_opt_size ||
        nt.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXCEPTION) {
        return;
    }

    const IMAGE_DATA_DIRECTORY exc_dir =
        nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (exc_dir.VirtualAddress == 0u ||
        exc_dir.Size < sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY) ||
        exc_dir.VirtualAddress >= ctx.image_size ||
        exc_dir.Size > (ctx.image_size - exc_dir.VirtualAddress)) {
        return;
    }

    ctx.exception_rva = exc_dir.VirtualAddress;
    ctx.exception_size = exc_dir.Size;
    ctx.valid = true;
}

struct PdataScanBatchContext {
    const uint8_t* image_begin = nullptr;
    const uint8_t* image_end = nullptr;
    const IMAGE_RUNTIME_FUNCTION_ENTRY* table = nullptr;
    std::size_t entry_count = 0u;
    std::atomic<std::size_t> cursor{0u};
    DiscoveredNativeHandler* out_buffer = nullptr;
    std::size_t out_capacity = 0u;
    std::atomic<std::size_t> out_count{0u};
};

static_assert(std::is_trivially_destructible_v<PdataScanBatchContext>);

void scan_pdata_batch_thunk(void* user)
{
    auto& ctx = *static_cast<PdataScanBatchContext*>(user);
    const auto image_size = static_cast<std::size_t>(ctx.image_end - ctx.image_begin);
    std::size_t cursor = ctx.cursor.load(std::memory_order_relaxed);
    std::size_t out_count = ctx.out_count.load(std::memory_order_relaxed);

    while (cursor < ctx.entry_count && out_count < ctx.out_capacity) {
        const std::size_t idx = cursor++;
        ctx.cursor.store(cursor, std::memory_order_relaxed);

        IMAGE_RUNTIME_FUNCTION_ENTRY rf{};
        std::memcpy(&rf, ctx.table + idx, sizeof(rf));
        if (rf.BeginAddress == 0u || rf.BeginAddress >= image_size)
            continue;

        const uint8_t* entry_ptr = ctx.image_begin + rf.BeginAddress;
        uint64_t hash = 0u;
        if (extract_gta6_native_hash_from_stub(entry_ptr, ctx.image_begin, ctx.image_end, 0u,
                                               hash)) {
            ctx.out_buffer[out_count++] = DiscoveredNativeHandler{
                hash,
                const_cast<uint8_t*>(entry_ptr),
            };
            ctx.out_count.store(out_count, std::memory_order_relaxed);
        }
    }
}

std::vector<DiscoveredNativeHandler> discover_pdata_native_handlers(uint64_t image_base,
                                                                    uint32_t image_size)
{
    std::vector<DiscoveredNativeHandler> discovered;
    if (image_base == 0u || image_size < sizeof(IMAGE_DOS_HEADER))
        return discovered;

    const auto* image_begin =
        reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(image_base));
    const uint8_t* image_end = image_begin + image_size;

    PdataDirectoryContext dir_ctx{};
    dir_ctx.image_begin = image_begin;
    dir_ctx.image_size = image_size;
    const auto dir_report = vise::core::invoke_guarded(read_pdata_directory_thunk, &dir_ctx);
    if (dir_report.faulted || !dir_ctx.valid)
        return discovered;

    const auto* table = reinterpret_cast<const IMAGE_RUNTIME_FUNCTION_ENTRY*>(
        image_begin + dir_ctx.exception_rva);
    const std::size_t entry_count =
        static_cast<std::size_t>(dir_ctx.exception_size) / sizeof(IMAGE_RUNTIME_FUNCTION_ENTRY);

    constexpr std::size_t max_faults = 64u;
    std::size_t faults = 0u;
    std::size_t cursor = 0u;
    std::array<DiscoveredNativeHandler, 256> batch{};

    while (cursor < entry_count && faults < max_faults) {
        PdataScanBatchContext scan_ctx{};
        scan_ctx.image_begin = image_begin;
        scan_ctx.image_end = image_end;
        scan_ctx.table = table;
        scan_ctx.entry_count = entry_count;
        scan_ctx.cursor.store(cursor, std::memory_order_relaxed);
        scan_ctx.out_buffer = batch.data();
        scan_ctx.out_capacity = batch.size();
        scan_ctx.out_count.store(0u, std::memory_order_relaxed);

        const auto report = vise::core::invoke_guarded(scan_pdata_batch_thunk, &scan_ctx);
        const std::size_t produced =
            std::min<std::size_t>(scan_ctx.out_count.load(std::memory_order_relaxed),
                                  batch.size());
        for (std::size_t i = 0u; i < produced; ++i)
            discovered.push_back(batch[i]);

        const std::size_t next_cursor = scan_ctx.cursor.load(std::memory_order_relaxed);
        if (report.faulted) {
            ++faults;
            cursor = (next_cursor > cursor) ? next_cursor : (cursor + 1u);
        } else {
            cursor = next_cursor;
            if (produced == 0u && cursor < entry_count)
                break;
        }
    }

    return discovered;
}

struct LiveNativeInvokeContext {
    Gta6NativeHandlerFn handler = nullptr;
    Gta6NativeCallCtx* call_ctx = nullptr;
};

void invoke_gta6_native_thunk(void* user)
{
    const auto& ctx = *static_cast<const LiveNativeInvokeContext*>(user);
    ctx.handler(ctx.call_ctx);
}

void log_runtime_fault(std::string_view prefix,
                       const void* target,
                       const vise::core::FaultReport& report) noexcept;

vise_status_t live_gta6_native_trampoline(void* user,
                                          vise::core::NativeCallContext& ctx) noexcept
{
    const auto handler = reinterpret_cast<Gta6NativeHandlerFn>(user);
    if (!handler)
        return VISE_ERR_INTERNAL;
    if (!has_valid_title_thread_tls())
        return VISE_ERR_UNAVAILABLE;

    // 32-byte alignment satisfies AVX2 vmovaps/vmovups instructions emitted by GTA VI 1.0.2.1
    // native handlers. Some struct-returning natives (e.g. OBJECT::_COMPUTE_OBJECT_PATH_POINT
    // 0xFCE6DF4CC56FA9C8) write up to 80 bytes (10 qwords) via AVX2 vmovups ymm into
    // Gta6NativeCallCtx::result; a 128-byte (16-qword) zeroed scratch buffer prevents any
    // stack overflow while preserving ABI 1.1's 4-qword return copy into ctx.returns.
    constexpr std::size_t kGta6ResultScratchQwords = 16u;
    static_assert(kGta6ResultScratchQwords * sizeof(uint64_t) >= 128u);
    static_assert(kGta6ResultScratchQwords >= vise::core::NativeCallContext::max_native_returns);

    alignas(32) uint64_t args_buf[vise::core::NativeCallContext::max_native_args]{};
    alignas(32) uint64_t res_buf[kGta6ResultScratchQwords]{};

    const uint32_t count =
        ctx.arg_count <= vise::core::NativeCallContext::max_native_args
            ? ctx.arg_count
            : static_cast<uint32_t>(vise::core::NativeCallContext::max_native_args);
    for (uint32_t i = 0u; i < count; ++i)
        args_buf[i] = ctx.args[i];

    Gta6NativeCallCtx native_ctx{
        args_buf,
        res_buf,
        static_cast<int32_t>(count),
        0,
    };
    LiveNativeInvokeContext invoke_ctx{handler, &native_ctx};
    const auto report = vise::core::invoke_guarded(invoke_gta6_native_thunk, &invoke_ctx);
    if (report.faulted) {
        log_runtime_fault("live native trampoline faulted", user, report);
        return VISE_ERR_INTERNAL;
    }

    ctx.return_count = static_cast<uint32_t>(vise::core::NativeCallContext::max_native_returns);
    for (uint32_t i = 0u; i < ctx.return_count; ++i)
        ctx.returns[i] = res_buf[i];
    return VISE_OK;
}

void script_tick_detour(void* script_thread)
{
    auto* orig = reinterpret_cast<Gta6ScriptInterpFn>(g_script_bridge.original_interp.load(std::memory_order_acquire));
    if (orig)
        orig(script_thread);

    if (!g_script_bridge.active.load(std::memory_order_acquire))
        return;

    thread_local bool in_vise_tick = false;
    if (in_vise_tick)
        return;

    if (g_script_bridge.dispatch_lock.test_and_set(std::memory_order_acquire))
        return;

    g_script_bridge.in_dispatch.fetch_add(1u, std::memory_order_acq_rel);
    struct DispatchScopeGuard {
        bool& reentrancy_flag;
        ~DispatchScopeGuard() noexcept
        {
            reentrancy_flag = false;
            g_script_bridge.in_dispatch.fetch_sub(1u, std::memory_order_acq_rel);
            g_script_bridge.dispatch_lock.clear(std::memory_order_release);
        }
    } guard{in_vise_tick};

    if (g_script_bridge.active.load(std::memory_order_acquire) && g_script_bridge.core) {
        const auto now = std::chrono::steady_clock::now();
        if (!g_script_bridge.initialized_clock) {
            g_script_bridge.last_tick = now;
            g_script_bridge.next_tick = now;
            g_script_bridge.initialized_clock = true;
        }
        if (now >= g_script_bridge.next_tick && has_valid_title_thread_tls()) {
            const double raw_dt =
                std::chrono::duration<double>(now - g_script_bridge.last_tick).count();
            g_script_bridge.last_tick = now;
            const double dt_seconds = std::clamp(raw_dt, 0.001, 0.25);

            in_vise_tick = true;
            try {
                std::lock_guard<std::mutex> core_lock(g_core_dispatch_mutex);
                if (g_script_bridge.active.load(std::memory_order_acquire) && g_script_bridge.core) {
                    (void)g_script_bridge.core->dispatch(dt_seconds);
                }
            } catch (...) {
            }
            in_vise_tick = false;

            const uint64_t ticks =
                g_script_bridge.total_ticks.fetch_add(1u, std::memory_order_relaxed) + 1u;
            g_tick_count.store(ticks, std::memory_order_relaxed);
            g_script_bridge.next_tick = now + g_script_bridge.tick_interval;
        }
    }
}

std::string path_to_utf8(const std::filesystem::path& path)
{
    const auto utf8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
}

std::filesystem::path utf8_to_path(std::string_view utf8)
{
    std::u8string u8;
    u8.reserve(utf8.size());
    for (char ch : utf8)
        u8.push_back(static_cast<char8_t>(static_cast<unsigned char>(ch)));
    return std::filesystem::path(u8);
}

std::string format_hex_u32(uint32_t value)
{
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string out = "0x00000000";
    for (std::size_t i = 0; i < 8u; ++i) {
        const unsigned shift = static_cast<unsigned>((7u - i) * 4u);
        out[2u + i] = digits[(value >> shift) & 0x0Fu];
    }
    return out;
}

std::string format_hex_u64(uint64_t value)
{
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string out = "0x0000000000000000";
    for (std::size_t i = 0; i < 16u; ++i) {
        const unsigned shift = static_cast<unsigned>((15u - i) * 4u);
        out[2u + i] = digits[(value >> shift) & 0x0Fu];
    }
    return out;
}

std::string_view log_level_label(vise_log_level_t level) noexcept
{
    switch (level) {
    case VISE_LOG_TRACE: return "TRACE";
    case VISE_LOG_DEBUG: return "DEBUG";
    case VISE_LOG_INFO:  return "INFO";
    case VISE_LOG_WARN:  return "WARN";
    case VISE_LOG_ERROR: return "ERROR";
    default:             return "INFO";
    }
}

std::string format_config_summary(const vise::core::CoreConfig& config)
{
    return "tick_hz=" + std::to_string(config.tick_hz) +
           " poll_interval_ms=" + std::to_string(config.poll_interval_ms) +
           " log_level=" + std::string(log_level_label(config.min_log_level)) +
           " enable_luau_watch=" + std::string(config.enable_luau_watch ? "true" : "false") +
           " enable_overlay=" + std::string(config.enable_overlay ? "true" : "false") +
           " profiles_dir='" + config.profiles_dir +
           "' plugins_dir='" + config.plugins_dir +
           "' scripts_dir='" + config.scripts_dir + "'";
}

char8_t to_ascii_lower(char8_t ch) noexcept
{
    if (ch >= u8'A' && ch <= u8'Z')
        return static_cast<char8_t>(ch - u8'A' + u8'a');
    return ch;
}

bool has_json_extension(const std::filesystem::path& path)
{
    const auto ext = path.extension().u8string();
    if (ext.size() != 5u)
        return false;

    return ext[0] == u8'.' &&
           to_ascii_lower(ext[1]) == u8'j' &&
           to_ascii_lower(ext[2]) == u8's' &&
           to_ascii_lower(ext[3]) == u8'o' &&
           to_ascii_lower(ext[4]) == u8'n';
}

bool is_native_map_filename(const std::filesystem::path& path)
{
    constexpr std::u8string_view prefix = u8"natives";
    const auto filename = path.filename().u8string();
    if (filename.size() < prefix.size())
        return false;

    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (to_ascii_lower(filename[i]) != prefix[i])
            return false;
    }
    return true;
}

bool read_native_map_file(const std::filesystem::path& path,
                          std::string& out_contents,
                          std::string& out_error)
{
    constexpr std::size_t max_native_map_bytes = 16u * 1024u * 1024u;

    std::error_code ec;
    if (std::filesystem::is_directory(path, ec)) {
        out_error = "native map path is a directory";
        return false;
    }

    std::ifstream stream(path, std::ios::in | std::ios::binary);
    if (!stream.is_open()) {
        out_error = "failed to open native map file";
        return false;
    }

    out_contents.clear();
    std::array<char, 4096> buffer{};
    while (stream) {
        stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize count = stream.gcount();
        if (count > 0) {
            const auto chunk_size = static_cast<std::size_t>(count);
            if (out_contents.size() > max_native_map_bytes - chunk_size) {
                out_error = "native map file exceeds maximum supported size";
                return false;
            }
            out_contents.append(buffer.data(), chunk_size);
        }
    }

    if (stream.bad()) {
        out_error = "failed to read native map file";
        return false;
    }

    return true;
}

std::optional<std::filesystem::path> module_directory(HMODULE module)
{
    if (!module)
        return std::nullopt;

    std::size_t capacity = 512u;
    while (capacity <= 32768u) {
        std::wstring buffer(capacity, L'\0');
        const DWORD written = GetModuleFileNameW(
            module, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (written == 0u)
            return std::nullopt;
        if (static_cast<std::size_t>(written) < buffer.size()) {
            buffer.resize(static_cast<std::size_t>(written));
            return std::filesystem::path(buffer).parent_path();
        }
        capacity *= 2u;
    }

    return std::nullopt;
}

class CoreRuntime {
public:
    CoreRuntime() = default;

    ~CoreRuntime()
    {
        // During abnormal process termination without an explicit shutdown,
        // avoid std::terminate from a joinable thread handle.
        if (worker_.joinable())
            worker_.detach();
    }

    CoreRuntime(const CoreRuntime&) = delete;
    CoreRuntime& operator=(const CoreRuntime&) = delete;

    int bootstrap(const wchar_t* root_dir)
    {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        if (active_)
            return 1;

        std::filesystem::path root_path;
        if (root_dir != nullptr && root_dir[0] != L'\0') {
            root_path = std::filesystem::path(root_dir);
        } else {
            const auto dir = module_directory(g_core_module);
            if (!dir.has_value() || dir->empty()) {
                g_state.store(VISE_CORE_FAILED, std::memory_order_release);
                return 0;
            }
            root_path = *dir;
        }

        if (!root_path.is_absolute()) {
            std::error_code abs_ec;
            const auto abs_root = std::filesystem::absolute(root_path, abs_ec);
            if (!abs_ec && !abs_root.empty())
                root_path = abs_root;
        }

        std::error_code dir_ec;
        if (!std::filesystem::is_directory(root_path, dir_ec) || dir_ec) {
            g_state.store(VISE_CORE_FAILED, std::memory_order_release);
            return 0;
        }

        if (!open_log(root_path / L"vise.log")) {
            g_state.store(VISE_CORE_FAILED, std::memory_order_release);
            return 0;
        }

        log(VISE_LOG_INFO, "vise_core bootstrap started; root=" + path_to_utf8(root_path));

        const auto config_result = vise::core::load_core_config_file(root_path / L"vise.ini");
        vise::core::CoreConfig config{};
        if (config_result.ok) {
            config = config_result.config;
            if (config_result.file_found) {
                log(VISE_LOG_INFO,
                    "loaded config from 'vise.ini': " + format_config_summary(config));
            } else {
                log(VISE_LOG_INFO,
                    "vise.ini not found; using defaults: " + format_config_summary(config));
            }
        } else {
            log(VISE_LOG_WARN,
                "failed to parse 'vise.ini' (" + config_result.error +
                    "); falling back to defaults: " + format_config_summary(config));
        }
        min_log_level_.store(static_cast<int32_t>(config.min_log_level),
                             std::memory_order_relaxed);

        auto loaded = load_profiles_and_maps(root_path / utf8_to_path(config.profiles_dir));

        g_loaded_plugins.store(0u, std::memory_order_relaxed);
        g_failed_plugins.store(0u, std::memory_order_relaxed);
        g_matched_image_base.store(0u, std::memory_order_relaxed);
        g_tick_count.store(0u, std::memory_order_relaxed);
        g_luau_watch_active.store(0u, std::memory_order_relaxed);
        g_state.store(VISE_CORE_WAITING_FOR_IMAGE, std::memory_order_release);

        {
            std::lock_guard<std::mutex> wait_lock(wait_mutex_);
            stop_requested_ = false;
        }

        try {
            worker_ = std::thread(&CoreRuntime::worker_main,
                                  this,
                                  root_path,
                                  config,
                                  std::move(loaded.profiles),
                                  std::move(loaded.native_maps));
        } catch (...) {
            log(VISE_LOG_ERROR, "failed to spawn vise_core worker thread");
            g_state.store(VISE_CORE_FAILED, std::memory_order_release);
            close_log();
            return 0;
        }

        active_ = true;
        return 1;
    }

    void shutdown()
    {
        std::lock_guard<std::mutex> lock(lifecycle_mutex_);
        if (!active_) {
            g_state.store(VISE_CORE_STOPPED, std::memory_order_release);
            return;
        }

        {
            std::lock_guard<std::mutex> wait_lock(wait_mutex_);
            stop_requested_ = true;
        }
        wait_cv_.notify_all();

        if (worker_.joinable()) {
            if (worker_.get_id() == std::this_thread::get_id()) {
                worker_.detach();
            } else {
                worker_.join();
            }
        }

        g_loaded_plugins.store(0u, std::memory_order_relaxed);
        g_failed_plugins.store(0u, std::memory_order_relaxed);
        g_matched_image_base.store(0u, std::memory_order_relaxed);
        g_tick_count.store(0u, std::memory_order_relaxed);
        g_luau_watch_active.store(0u, std::memory_order_relaxed);
        g_state.store(VISE_CORE_STOPPED, std::memory_order_release);
        active_ = false;

        log(VISE_LOG_INFO, "vise_core shutdown complete");
        close_log();
    }

    void log_error(std::string_view message) noexcept
    {
        try {
            log(VISE_LOG_ERROR, message);
        } catch (...) {
        }
    }

private:
    bool open_log(const std::filesystem::path& path)
    {
        std::lock_guard<std::mutex> lock(log_mutex_);
        if (log_stream_.is_open())
            log_stream_.close();
        log_stream_.open(path, std::ios::out | std::ios::trunc | std::ios::binary);
        return log_stream_.is_open();
    }

    void close_log()
    {
        std::lock_guard<std::mutex> lock(log_mutex_);
        if (log_stream_.is_open()) {
            log_stream_.flush();
            log_stream_.close();
        }
    }

    void log(vise_log_level_t level, std::string_view message)
    {
        std::lock_guard<std::mutex> lock(log_mutex_);
        if (!log_stream_.is_open())
            return;

        const std::string_view label = log_level_label(level);
        log_stream_.write("[", 1);
        log_stream_.write(label.data(), static_cast<std::streamsize>(label.size()));
        log_stream_.write("] ", 2);
        if (!message.empty())
            log_stream_.write(message.data(), static_cast<std::streamsize>(message.size()));
        log_stream_.write("\n", 1);
        log_stream_.flush();
    }

    static void plugin_log_sink(void* context,
                                vise_log_level_t level,
                                vise_str_view_t message) noexcept
    {
        if (!context)
            return;
        try {
            auto* self = static_cast<CoreRuntime*>(context);
            const int32_t threshold = self->min_log_level_.load(std::memory_order_relaxed);
            if (static_cast<int32_t>(level) < threshold)
                return;
            std::string_view view;
            if (message.data != nullptr && message.len > 0u)
                view = std::string_view(message.data, message.len);
            self->log(level, view);
        } catch (...) {
        }
    }

    struct ProfileCatalog {
        std::vector<vise::core::Profile> profiles;
        std::vector<vise::core::NativeMapParseResult> native_maps;
    };

    ProfileCatalog load_profiles_and_maps(const std::filesystem::path& profiles_dir)
    {
        ProfileCatalog catalog{};

        std::error_code ec;
        std::filesystem::directory_iterator it(profiles_dir, ec);
        if (ec) {
            log(VISE_LOG_WARN,
                "profiles directory unavailable: '" + path_to_utf8(profiles_dir) + "'");
            return catalog;
        }

        struct Candidate {
            std::u8string sort_key;
            std::filesystem::path path;
        };

        std::vector<Candidate> candidates;
        const std::filesystem::directory_iterator end;
        while (it != end) {
            const auto& entry = *it;
            std::error_code entry_ec;
            const bool regular = entry.is_regular_file(entry_ec);
            if (!entry_ec && regular && has_json_extension(entry.path())) {
                candidates.push_back(Candidate{
                    entry.path().filename().u8string(),
                    entry.path(),
                });
            }
            it.increment(ec);
            if (ec)
                break;
        }

        std::sort(candidates.begin(), candidates.end(),
                  [](const Candidate& lhs, const Candidate& rhs) {
                      if (lhs.sort_key != rhs.sort_key)
                          return lhs.sort_key < rhs.sort_key;
                      return lhs.path.u8string() < rhs.path.u8string();
                  });

        std::size_t native_map_files_loaded = 0u;
        std::size_t native_map_entries_loaded = 0u;

        for (const auto& candidate : candidates) {
            const std::string filename = path_to_utf8(candidate.path.filename());
            if (is_native_map_filename(candidate.path)) {
                std::string raw_json;
                std::string io_error;
                if (!read_native_map_file(candidate.path, raw_json, io_error)) {
                    log(VISE_LOG_WARN,
                        "failed to load native map '" + filename + "': " + io_error);
                    continue;
                }

                auto map_result = vise::core::parse_native_map_json(raw_json);
                if (map_result.error == vise::core::NativeMapError::none) {
                    ++native_map_files_loaded;
                    native_map_entries_loaded += map_result.entries.size();
                    std::string details = "loaded native map";
                    if (!map_result.build.empty())
                        details += " build='" + map_result.build + "'";
                    details += " entries=" + std::to_string(map_result.entries.size()) +
                               " from '" + filename + "'";
                    log(VISE_LOG_INFO, details);
                    catalog.native_maps.push_back(std::move(map_result));
                } else {
                    log(VISE_LOG_WARN,
                        "failed to parse native map '" + filename + "': " + map_result.message);
                }
                continue;
            }

            auto result = vise::core::load_profile_file(candidate.path);
            if (result.error == vise::core::ProfileError::none) {
                log(VISE_LOG_INFO,
                    "loaded profile build='" + result.profile.build +
                        "' executable='" + result.profile.executable +
                        "' image_size=" + std::to_string(result.profile.pe_image_size) +
                        " coff_timestamp=" + format_hex_u32(result.profile.coff_timestamp) +
                        " from '" + filename + "'");
                catalog.profiles.push_back(std::move(result.profile));
            } else {
                log(VISE_LOG_WARN,
                    "failed to load profile '" + filename + "': " + result.message);
            }
        }

        if (native_map_files_loaded > 0u) {
            log(VISE_LOG_INFO,
                "native map catalog load complete: files=" +
                    std::to_string(native_map_files_loaded) +
                    ", entries=" + std::to_string(native_map_entries_loaded));
        }

        if (catalog.profiles.empty()) {
            log(VISE_LOG_WARN,
                "no valid profiles loaded from '" + path_to_utf8(profiles_dir) + "'");
        }

        return catalog;
    }

    void worker_main(std::filesystem::path root_path,
                     vise::core::CoreConfig config,
                     std::vector<vise::core::Profile> profiles,
                     std::vector<vise::core::NativeMapParseResult> native_maps)
    {
        try {
            std::optional<vise::core::MappedImageMatch> match;
            const vise::core::Profile* matched_profile = nullptr;
            const auto poll_interval = std::chrono::milliseconds(config.poll_interval_ms);

            while (true) {
                for (const auto& profile : profiles) {
                    auto candidate = vise::core::find_mapped_pe_for_profile(profile);
                    if (candidate.has_value()) {
                        match = std::move(candidate);
                        matched_profile = &profile;
                        break;
                    }
                }

                if (match.has_value())
                    break;

                std::unique_lock<std::mutex> lock(wait_mutex_);
                if (wait_cv_.wait_for(lock, poll_interval,
                                      [this]() { return stop_requested_; })) {
                    log(VISE_LOG_INFO, "shutdown requested before target image match");
                    return;
                }
            }

            const auto matched_base = static_cast<uint64_t>(match->base_address);
            log(VISE_LOG_INFO,
                "matched target image: build='" + matched_profile->build +
                    "' executable='" + matched_profile->executable +
                    "' base=" + format_hex_u64(matched_base) +
                    " image_size=" + std::to_string(match->identity.image_size) +
                    " coff_timestamp=" + format_hex_u32(match->identity.coff_timestamp));

            vise::core::NativeRegistry native_registry{};
            std::unordered_map<uint64_t, std::string_view> known_native_names;
            std::size_t named_natives = 0u;
            std::size_t unverified_natives = 0u;
            for (const auto& map : native_maps) {
                if (!map.build.empty() && map.build != matched_profile->build)
                    continue;
                for (const auto& entry : map.entries) {
                    if (entry.hash == 0u)
                        continue;
                    if (!entry.name.empty())
                        known_native_names.emplace(entry.hash, std::string_view(entry.name));
                    if (!entry.rva.has_value())
                        continue;
                    if (*entry.rva >= match->identity.image_size) {
                        ++unverified_natives;
                        continue;
                    }
                    void* handler_addr =
                        reinterpret_cast<void*>(static_cast<uintptr_t>(matched_base + *entry.rva));
                    if (!verify_gta6_native_handler(handler_addr,
                                                    matched_base,
                                                    match->identity.image_size,
                                                    entry.hash)) {
                        ++unverified_natives;
                        continue;
                    }
                    if (native_registry.register_native(
                            entry.hash, &live_gta6_native_trampoline, handler_addr, entry.name) ==
                        VISE_OK) {
                        if (!entry.name.empty())
                            ++named_natives;
                    }
                }
            }
            if (named_natives > 0u || unverified_natives > 0u) {
                log(VISE_LOG_INFO,
                    "live native handler verification: verified=" +
                        std::to_string(named_natives) +
                        ", skipped=" + std::to_string(unverified_natives));
            }

            const auto pdata_discovered =
                discover_pdata_native_handlers(matched_base, match->identity.image_size);
            for (const auto& item : pdata_discovered) {
                if (native_registry.contains(item.hash))
                    continue;
                std::string_view canonical_name{};
                if (const auto it = known_native_names.find(item.hash);
                    it != known_native_names.end()) {
                    canonical_name = it->second;
                }
                if (native_registry.register_native(
                        item.hash, &live_gta6_native_trampoline, item.handler_addr,
                        canonical_name) == VISE_OK) {
                    if (!canonical_name.empty())
                        ++named_natives;
                }
            }

            log(VISE_LOG_INFO,
                "live native discovery complete: named=" + std::to_string(named_natives) +
                    ", pdata_total=" + std::to_string(pdata_discovered.size()) +
                    ", total_registered=" + std::to_string(native_registry.count()));

            vise::offline::Core core(&CoreRuntime::plugin_log_sink, this, config.enable_overlay);
            if (native_registry.count() > 0u) {
                core.set_native_registry(&native_registry);
                log(VISE_LOG_INFO,
                    "native registry attached to core (count=" +
                        std::to_string(native_registry.count()) + ")");
            }
            vise::offline::PluginManager manager(core);

            const std::filesystem::path plugins_dir =
                root_path / utf8_to_path(config.plugins_dir);
            std::error_code plugins_ec;
            if (!std::filesystem::is_directory(plugins_dir, plugins_ec) || plugins_ec) {
                log(VISE_LOG_WARN,
                    "plugins directory unavailable: '" + path_to_utf8(plugins_dir) + "'");
            }

            const auto report = manager.load_directory(plugins_dir);
            for (const auto& plugin_name : manager.loaded_names()) {
                log(VISE_LOG_INFO, "loaded plugin '" + plugin_name + "'");
            }
            for (const auto& failure : report.failures) {
                log(VISE_LOG_ERROR, failure.message);
            }
            log(VISE_LOG_INFO,
                "plugin directory load complete: loaded=" + std::to_string(report.loaded) +
                    ", failed=" + std::to_string(report.failures.size()));

            if (config.enable_luau_watch) {
                const auto watch_dir =
                    manager.find_loaded_symbol<vise_luau_watch_directory_fn>(
                        "vise_luau_watch_directory");
                if (watch_dir != nullptr) {
                    std::filesystem::path scripts_dir =
                        root_path / utf8_to_path(config.scripts_dir);
                    if (!scripts_dir.is_absolute()) {
                        std::error_code abs_ec;
                        const auto abs_scripts = std::filesystem::absolute(scripts_dir, abs_ec);
                        if (!abs_ec && !abs_scripts.empty())
                            scripts_dir = abs_scripts;
                    }

                    std::error_code scripts_ec;
                    if (std::filesystem::is_directory(scripts_dir, scripts_ec) && !scripts_ec) {
                        const std::string utf8_scripts_dir = path_to_utf8(scripts_dir);
                        const vise_status_t watch_status = watch_dir(vise::view(utf8_scripts_dir));
                        if (watch_status == VISE_OK) {
                            g_luau_watch_active.store(1u, std::memory_order_relaxed);
                            log(VISE_LOG_INFO,
                                "luau directory watch active: '" + utf8_scripts_dir + "'");
                        } else {
                            log(VISE_LOG_WARN,
                                "vise_luau_watch_directory failed for '" + utf8_scripts_dir +
                                    "' (status=" + std::string(vise_status_name(watch_status)) +
                                    ")");
                        }
                    } else {
                        log(VISE_LOG_INFO,
                            "luau directory watch skipped; directory unavailable: '" +
                                path_to_utf8(scripts_dir) + "'");
                    }
                }
            }

            const auto loaded_count = static_cast<uint32_t>(
                std::min<std::size_t>(report.loaded, std::numeric_limits<uint32_t>::max()));
            const auto failed_count = static_cast<uint32_t>(
                std::min<std::size_t>(report.failures.size(),
                                      std::numeric_limits<uint32_t>::max()));

            g_loaded_plugins.store(loaded_count, std::memory_order_relaxed);
            g_failed_plugins.store(failed_count, std::memory_order_relaxed);
            g_matched_image_base.store(matched_base, std::memory_order_relaxed);
            g_tick_count.store(0u, std::memory_order_relaxed);
            g_state.store(VISE_CORE_ACTIVE, std::memory_order_release);

#if defined(VISE_CORE_HAS_DX12_OVERLAY) && VISE_CORE_HAS_DX12_OVERLAY
            vise::core::Dx12ImGuiOverlay overlay{};
            bool overlay_installed = false;
            vise_luau_set_ui_bridge_fn luau_set_ui_bridge = nullptr;
            vise_luau_ui_bridge_v1 luau_ui_bridge{};
            bool luau_ui_bound = false;
            if (config.enable_overlay) {
                luau_set_ui_bridge = manager.find_loaded_symbol<vise_luau_set_ui_bridge_fn>(
                    "vise_luau_set_ui_bridge");
                const auto luau_dispatch_ui =
                    manager.find_loaded_symbol<vise_luau_dispatch_ui_fn>(
                        "vise_luau_dispatch_ui");

                vise::core::Dx12ImGuiOverlay::Config overlay_cfg{};
                overlay_cfg.prefer_warp = false;
                overlay_cfg.enable_f2_toggle = false;
                overlay_cfg.use_default_window = false;
                overlay.set_render_fn([&core]() {
                    std::unique_lock<std::mutex> core_lock(g_core_dispatch_mutex, std::try_to_lock);
                    if (core_lock.owns_lock()) {
                        (void)core.dispatch_ui();
                    }
                });
                if (luau_set_ui_bridge != nullptr && luau_dispatch_ui != nullptr) {
                    const auto imgui_bridge = vise::core::make_imgui_ui_draw_bridge();
                    luau_ui_bridge.size = sizeof(vise_luau_ui_bridge_v1);
                    luau_ui_bridge.ctx = imgui_bridge.ctx;
                    luau_ui_bridge.begin_window = imgui_bridge.begin_window;
                    luau_ui_bridge.end_window = imgui_bridge.end_window;
                    luau_ui_bridge.text = imgui_bridge.text;
                    luau_ui_bridge.button = imgui_bridge.button;
                    luau_ui_bridge.checkbox = imgui_bridge.checkbox;
                    luau_ui_bridge.slider_float = imgui_bridge.slider_float;
                    luau_ui_bridge.slider_int = imgui_bridge.slider_int;
                    luau_ui_bridge.separator = imgui_bridge.separator;
                    luau_ui_bridge.same_line = imgui_bridge.same_line;
                    luau_ui_bridge.push_color = imgui_bridge.push_style_color;
                    luau_ui_bridge.pop_color = imgui_bridge.pop_style_color;
                    luau_ui_bridge.draw_rect = imgui_bridge.draw_rect;
                    luau_ui_bridge.draw_text = imgui_bridge.draw_text;
                    luau_ui_bridge.draw_line = imgui_bridge.draw_line;
                    if (luau_set_ui_bridge(&luau_ui_bridge) == VISE_OK) {
                        luau_ui_bound = true;
                        overlay.set_hud_fn([&overlay, luau_dispatch_ui]() {
                            (void)luau_dispatch_ui(overlay.visible() ? 1 : 0);
                        });
                        log(VISE_LOG_INFO, "Luau custom UI/HUD bridge bound to DX12 ImGui overlay");
                    }
                }
                const HRESULT overlay_hr = overlay.install_auto_hook(overlay_cfg);
                if (SUCCEEDED(overlay_hr)) {
                    overlay_installed = true;
                    log(VISE_LOG_INFO, "DX12 ImGui overlay installed (toggle: Insert)");
                } else {
                    if (luau_ui_bound) {
                        (void)luau_set_ui_bridge(nullptr);
                        luau_ui_bound = false;
                    }
                    overlay.set_hud_fn({});
                    overlay.set_render_fn({});
                    log(VISE_LOG_WARN,
                        "DX12 ImGui overlay installation failed (hr=" +
                            format_hex_u32(static_cast<uint32_t>(overlay_hr)) +
                            "); continuing without overlay");
                }
            } else {
                log(VISE_LOG_INFO, "DX12 ImGui overlay disabled by config (enable_overlay=false)");
            }
#endif

            const uint32_t safe_tick_hz = std::max<uint32_t>(config.tick_hz, 1u);
            const auto tick_interval =
                std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                    std::chrono::duration<double>(1.0 / static_cast<double>(safe_tick_hz)));

            vise::core::InlineHook script_hook{};
            bool using_script_thread_hook = false;
            if (matched_profile->script_tick.has_value() &&
                matched_profile->script_tick->rva < match->identity.image_size) {
                const auto& hook_cfg = *matched_profile->script_tick;
                void* target_addr = reinterpret_cast<void*>(
                    static_cast<uintptr_t>(matched_base + hook_cfg.rva));
                std::string hook_error;

                g_script_bridge.active.store(false, std::memory_order_relaxed);
                g_script_bridge.core = &core;
                g_script_bridge.tick_interval = tick_interval;
                g_script_bridge.total_ticks.store(0u, std::memory_order_relaxed);
                g_script_bridge.initialized_clock = false;
                g_script_bridge.original_interp.store(nullptr, std::memory_order_release);

                if (script_hook.install(target_addr,
                                        reinterpret_cast<void*>(&script_tick_detour),
                                        hook_cfg.prologue,
                                        hook_cfg.patch_len,
                                        &hook_error,
                                        &g_script_bridge.original_interp)) {
                    g_script_bridge.active.store(true, std::memory_order_release);
                    using_script_thread_hook = true;
                    log(VISE_LOG_INFO,
                        "script-thread inline hook installed at " +
                            format_hex_u64(matched_base + hook_cfg.rva) +
                            " (rva=" + format_hex_u32(hook_cfg.rva) +
                            ", patch_len=" + std::to_string(hook_cfg.patch_len) + ")");
                } else {
                    g_script_bridge.core = nullptr;
                    log(VISE_LOG_WARN,
                        "script-thread inline hook skipped (" + hook_error +
                            "); using worker tick loop");
                }
            }

            uint64_t total_ticks = 0u;
            if (using_script_thread_hook) {
                std::unique_lock<std::mutex> lock(wait_mutex_);
                wait_cv_.wait(lock, [this]() { return stop_requested_; });

                g_script_bridge.active.store(false, std::memory_order_release);
                const auto drain_deadline =
                    std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
                while (g_script_bridge.in_dispatch.load(std::memory_order_acquire) != 0u &&
                       std::chrono::steady_clock::now() < drain_deadline) {
                    std::this_thread::yield();
                }
                (void)script_hook.uninstall();
                {
                    std::lock_guard<std::mutex> core_lock(g_core_dispatch_mutex);
                    g_script_bridge.core = nullptr;
                }
                g_script_bridge.original_interp.store(nullptr, std::memory_order_release);
                total_ticks = g_script_bridge.total_ticks.load(std::memory_order_relaxed);
                log(VISE_LOG_INFO, "script-thread inline hook uninstalled");
            } else {
                auto last_tick = std::chrono::steady_clock::now();
                auto next_tick = last_tick + tick_interval;

                while (true) {
                    {
                        std::unique_lock<std::mutex> lock(wait_mutex_);
                        const auto wait_now = std::chrono::steady_clock::now();
                        const auto remaining = (next_tick > wait_now)
                                                   ? (next_tick - wait_now)
                                                   : std::chrono::steady_clock::duration::zero();
                        if (wait_cv_.wait_for(lock, remaining,
                                              [this]() { return stop_requested_; }))
                            break;
                    }

                    const auto now = std::chrono::steady_clock::now();
                    const double raw_dt = std::chrono::duration<double>(now - last_tick).count();
                    last_tick = now;

                    const double dt_seconds = std::clamp(raw_dt, 0.001, 0.25);
                    {
                        std::lock_guard<std::mutex> core_lock(g_core_dispatch_mutex);
                        (void)core.dispatch(dt_seconds);
                    }
                    ++total_ticks;
                    g_tick_count.store(total_ticks, std::memory_order_relaxed);

                    next_tick += tick_interval;
                    if (next_tick < now)
                        next_tick = now + tick_interval;
                }
            }

#if defined(VISE_CORE_HAS_DX12_OVERLAY) && VISE_CORE_HAS_DX12_OVERLAY
            if (overlay_installed) {
                overlay.uninstall();
                overlay.set_hud_fn({});
                overlay.set_render_fn({});
                overlay_installed = false;
                log(VISE_LOG_INFO, "DX12 ImGui overlay uninstalled");
            }
            if (luau_ui_bound && luau_set_ui_bridge != nullptr) {
                (void)luau_set_ui_bridge(nullptr);
                luau_ui_bound = false;
            }
#endif

            core.set_native_registry(nullptr);
            log(VISE_LOG_INFO, "tick loop stopped; total_ticks=" + std::to_string(total_ticks));
            log(VISE_LOG_INFO, "unloading plugins");
            manager.unload_all();
            g_luau_watch_active.store(0u, std::memory_order_relaxed);
            log(VISE_LOG_INFO, "vise_core worker stopped");
        } catch (...) {
            g_script_bridge.active.store(false, std::memory_order_release);
            {
                std::lock_guard<std::mutex> core_lock(g_core_dispatch_mutex);
                g_script_bridge.core = nullptr;
            }
            g_script_bridge.original_interp.store(nullptr, std::memory_order_release);
            log(VISE_LOG_ERROR, "unexpected exception in vise_core worker thread");
            g_luau_watch_active.store(0u, std::memory_order_relaxed);
            g_state.store(VISE_CORE_FAILED, std::memory_order_release);
        }
    }

    std::mutex lifecycle_mutex_;
    std::mutex log_mutex_;
    std::ofstream log_stream_;
    std::atomic<int32_t> min_log_level_{static_cast<int32_t>(VISE_LOG_INFO)};
    std::mutex wait_mutex_;
    std::condition_variable wait_cv_;
    bool active_ = false;
    bool stop_requested_ = false;
    std::thread worker_;
};

CoreRuntime& runtime()
{
    // Intentionally immortal on process exit: destroying a joinable std::thread
    // during DLL_PROCESS_DETACH (lpvReserved != nullptr) calls std::terminate()
    // (0xC0000409) or deadlocks the loader lock. Explicit teardown uses
    // vise_core_shutdown().
    static CoreRuntime* instance = new CoreRuntime();
    return *instance;
}

void log_runtime_fault(std::string_view prefix,
                       const void* target,
                       const vise::core::FaultReport& report) noexcept
{
    try {
        std::string message(prefix);
        if (target != nullptr) {
            message += " (handler=";
            message += format_hex_u64(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(target)));
            message += ")";
        }
        message += ": ";
        message += vise::core::format_fault_report(report);
        runtime().log_error(message);
    } catch (...) {
    }
}

} // namespace

extern "C" {

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        g_core_module = hinst;
        DisableThreadLibraryCalls(hinst);
    }
    return TRUE;
}

VISE_CORE_API int VISE_CALL vise_core_bootstrap(const wchar_t* root_dir)
{
    try {
        return runtime().bootstrap(root_dir);
    } catch (...) {
        return 0;
    }
}

VISE_CORE_API int VISE_CALL vise_core_bootstrap_utf8(const char* root_dir)
{
    try {
        if (!root_dir || root_dir[0] == '\0')
            return runtime().bootstrap(nullptr);
        const std::wstring wide_root = utf8_to_path(root_dir).wstring();
        return runtime().bootstrap(wide_root.c_str());
    } catch (...) {
        return 0;
    }
}

VISE_CORE_API void VISE_CALL vise_core_shutdown(void)
{
    try {
        runtime().shutdown();
    } catch (...) {
    }
}

VISE_CORE_API int VISE_CALL vise_core_get_status(vise_core_status_info_t* out_status)
{
    if (!out_status || out_status->size < VISE_CORE_STATUS_INFO_V1_SIZE)
        return 0;

    const uint32_t requested_size = out_status->size;
    const uint32_t full_size = static_cast<uint32_t>(sizeof(vise_core_status_info_t));
    const uint32_t copy_size = (requested_size < full_size) ? requested_size : full_size;

    vise_core_status_info_t snapshot{};
    snapshot.size = copy_size;
    snapshot.state = g_state.load(std::memory_order_acquire);
    snapshot.loaded_plugins = g_loaded_plugins.load(std::memory_order_relaxed);
    snapshot.failed_plugins = g_failed_plugins.load(std::memory_order_relaxed);
    snapshot.matched_image_base = g_matched_image_base.load(std::memory_order_relaxed);
    snapshot.tick_count = g_tick_count.load(std::memory_order_relaxed);
    snapshot.luau_watch_active = g_luau_watch_active.load(std::memory_order_relaxed);
    snapshot.reserved = 0u;

    std::memcpy(out_status, &snapshot, copy_size);
    return 1;
}

} // extern "C"
