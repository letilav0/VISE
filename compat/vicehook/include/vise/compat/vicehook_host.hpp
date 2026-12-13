#pragma once

/*
 * RAII helper for VISE hosts (vise_core.dll and offline test hosts) to preload
 * and bind VISE's clean-room ViceHook.dll before loading plugins.
 */

#include <vise/compat/vicehook_bridge.h>
#include <vise/native_registry.hpp>
#include <vise/offline_core.hpp>
#include <vise/offline_module.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace vise::compat {

namespace detail {

inline char ascii_tolower_char(char ch) noexcept
{
    if (ch >= 'A' && ch <= 'Z')
        return static_cast<char>(ch - 'A' + 'a');
    return ch;
}

inline bool ascii_iequals(const char* a, const char* b) noexcept
{
    if (!a || !b)
        return false;
    while (*a != '\0' && *b != '\0') {
        if (ascii_tolower_char(*a) != ascii_tolower_char(*b))
            return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

#ifdef _WIN32
class ScopedReadHandle {
public:
    explicit ScopedReadHandle(const std::filesystem::path& path) noexcept
    {
        handle_ = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle_ == INVALID_HANDLE_VALUE)
            return;
        LARGE_INTEGER sz{};
        if (!GetFileSizeEx(handle_, &sz) || sz.QuadPart < 0) {
            CloseHandle(handle_);
            handle_ = INVALID_HANDLE_VALUE;
            return;
        }
        size_ = static_cast<uint64_t>(sz.QuadPart);
    }

    ~ScopedReadHandle() noexcept
    {
        if (handle_ != INVALID_HANDLE_VALUE)
            CloseHandle(handle_);
    }

    ScopedReadHandle(const ScopedReadHandle&) = delete;
    ScopedReadHandle& operator=(const ScopedReadHandle&) = delete;

    bool valid() const noexcept { return handle_ != INVALID_HANDLE_VALUE; }
    uint64_t size() const noexcept { return size_; }

    bool read_bytes(uint64_t offset, void* dst, std::size_t count) const noexcept
    {
        if (!valid() || count == 0u)
            return false;
        if (offset > size_ || count > size_ - offset || count > 0x7FFFFFFFu)
            return false;
        LARGE_INTEGER pos{};
        pos.QuadPart = static_cast<LONGLONG>(offset);
        DWORD got = 0;
        const auto want = static_cast<DWORD>(count);
        return SetFilePointerEx(handle_, pos, nullptr, FILE_BEGIN) != FALSE &&
               ReadFile(handle_, dst, want, &got, nullptr) != FALSE && got == want;
    }

    template <typename T>
    bool read_pod(uint64_t offset, T& out) const noexcept
    {
        return read_bytes(offset, &out, sizeof(T));
    }

private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    uint64_t size_ = 0;
};

inline bool inspect_pe64_vicehook_file(const std::filesystem::path& path,
                                       bool& out_imports_vicehook,
                                       bool& out_exports_vise_bind) noexcept
{
    out_imports_vicehook = false;
    out_exports_vise_bind = false;

    try {
        ScopedReadHandle file(path);
        if (!file.valid())
            return false;

        IMAGE_DOS_HEADER dos{};
        IMAGE_NT_HEADERS64 pe{};
        if (!file.read_pod(0u, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0)
            return false;
        const auto nt_off = static_cast<uint64_t>(dos.e_lfanew);
        if (!file.read_pod(nt_off, pe) || pe.Signature != IMAGE_NT_SIGNATURE ||
            pe.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
            pe.FileHeader.SizeOfOptionalHeader < offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory)) {
            return false;
        }

        const uint16_t num_sections = pe.FileHeader.NumberOfSections;
        if (num_sections > 256u)
            return false;
        std::vector<IMAGE_SECTION_HEADER> sections(num_sections);
        uint64_t sec_off = nt_off + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) +
                           pe.FileHeader.SizeOfOptionalHeader;
        for (auto& section : sections) {
            if (!file.read_pod(sec_off, section))
                return false;
            sec_off += sizeof(IMAGE_SECTION_HEADER);
        }

        const auto rva_to_offset = [&](uint64_t rva) -> std::optional<uint64_t> {
            for (const auto& section : sections) {
                if (rva < section.VirtualAddress)
                    continue;
                const uint64_t span = section.Misc.VirtualSize > section.SizeOfRawData
                                          ? section.Misc.VirtualSize
                                          : section.SizeOfRawData;
                const uint64_t delta = rva - section.VirtualAddress;
                if (delta < span && delta < section.SizeOfRawData &&
                    section.PointerToRawData <= file.size() &&
                    delta <= file.size() - section.PointerToRawData) {
                    return static_cast<uint64_t>(section.PointerToRawData) + delta;
                }
            }
            if (rva < pe.OptionalHeader.SizeOfHeaders && rva < file.size())
                return rva;
            return std::nullopt;
        };

        const auto read_rva_pod = [&](uint64_t rva, auto& value) -> bool {
            const auto off = rva_to_offset(rva);
            return off.has_value() && file.read_pod(*off, value);
        };

        const auto read_rva_cstr = [&](uint64_t rva, char* buf, std::size_t cap) -> bool {
            if (!buf || cap < 2u)
                return false;
            const auto off = rva_to_offset(rva);
            if (!off.has_value() || *off >= file.size())
                return false;
            const uint64_t avail = file.size() - *off;
            const std::size_t to_read = avail < cap ? static_cast<std::size_t>(avail) : cap;
            std::memset(buf, 0, cap);
            if (!file.read_bytes(*off, buf, to_read))
                return false;
            for (std::size_t i = 0; i < to_read; ++i) {
                if (buf[i] == '\0')
                    return true;
            }
            buf[cap - 1] = '\0';
            return false;
        };

        if (pe.OptionalHeader.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_EXPORT) {
            const auto exp_dir = pe.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
            IMAGE_EXPORT_DIRECTORY exp_tbl{};
            if (exp_dir.VirtualAddress != 0u && exp_dir.Size >= sizeof(exp_tbl) &&
                read_rva_pod(exp_dir.VirtualAddress, exp_tbl)) {
                const uint32_t limit =
                    exp_tbl.NumberOfNames < 65536u ? exp_tbl.NumberOfNames : 65536u;
                char sym[64]{};
                for (uint32_t i = 0; i < limit; ++i) {
                    DWORD name_rva = 0;
                    if (!read_rva_pod(
                            static_cast<uint64_t>(exp_tbl.AddressOfNames) +
                                static_cast<uint64_t>(i) * sizeof(DWORD),
                            name_rva)) {
                        break;
                    }
                    if (name_rva != 0u && read_rva_cstr(name_rva, sym, sizeof(sym)) &&
                        std::strcmp(sym, "vise_compat_vicehook_init") == 0) {
                        out_exports_vise_bind = true;
                        break;
                    }
                }
            }
        }

        if (pe.OptionalHeader.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_IMPORT) {
            const auto imp_dir = pe.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
            if (imp_dir.VirtualAddress != 0u &&
                imp_dir.Size >= sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
                char dll_name[128]{};
                for (uint32_t i = 0; i < 4096u; ++i) {
                    IMAGE_IMPORT_DESCRIPTOR desc{};
                    if (!read_rva_pod(
                            static_cast<uint64_t>(imp_dir.VirtualAddress) +
                                static_cast<uint64_t>(i) * sizeof(IMAGE_IMPORT_DESCRIPTOR),
                            desc)) {
                        break;
                    }
                    if (desc.OriginalFirstThunk == 0u && desc.TimeDateStamp == 0u &&
                        desc.ForwarderChain == 0u && desc.Name == 0u && desc.FirstThunk == 0u) {
                        break;
                    }
                    if (desc.Name != 0u && read_rva_cstr(desc.Name, dll_name, sizeof(dll_name)) &&
                        ascii_iequals(dll_name, "vicehook.dll")) {
                        out_imports_vicehook = true;
                        break;
                    }
                }
            }
        }

        if (!out_imports_vicehook &&
            pe.OptionalHeader.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT) {
            struct DelayImportDescriptor {
                uint32_t attrs;
                uint32_t dll_name_rva;
                uint32_t module_handle_rva;
                uint32_t iat_rva;
                uint32_t int_rva;
                uint32_t bound_iat_rva;
                uint32_t unload_iat_rva;
                uint32_t timestamp;
            };
            const auto dimp_dir =
                pe.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
            if (dimp_dir.VirtualAddress != 0u &&
                dimp_dir.Size >= sizeof(DelayImportDescriptor)) {
                char dll_name[128]{};
                for (uint32_t i = 0; i < 4096u; ++i) {
                    DelayImportDescriptor ddesc{};
                    if (!read_rva_pod(
                            static_cast<uint64_t>(dimp_dir.VirtualAddress) +
                                static_cast<uint64_t>(i) * sizeof(DelayImportDescriptor),
                            ddesc)) {
                        break;
                    }
                    if (ddesc.attrs == 0u && ddesc.dll_name_rva == 0u &&
                        ddesc.module_handle_rva == 0u && ddesc.iat_rva == 0u &&
                        ddesc.int_rva == 0u && ddesc.bound_iat_rva == 0u &&
                        ddesc.unload_iat_rva == 0u && ddesc.timestamp == 0u) {
                        break;
                    }
                    if ((ddesc.attrs & 1u) != 0u && ddesc.dll_name_rva != 0u &&
                        read_rva_cstr(ddesc.dll_name_rva, dll_name, sizeof(dll_name)) &&
                        ascii_iequals(dll_name, "vicehook.dll")) {
                        out_imports_vicehook = true;
                        break;
                    }
                }
            }
        }

        return true;
    } catch (...) {
        return false;
    }
}
#endif

} // namespace detail

// Returns true if a third-party ViceHook.dll (without vise_compat_vicehook_init)
// is already mapped in the current Windows process.
inline bool is_external_vicehook_loaded_in_process() noexcept
{
#ifdef _WIN32
    const HMODULE existing = GetModuleHandleW(L"ViceHook.dll");
    if (!existing)
        return false;
    return GetProcAddress(existing, "vise_compat_vicehook_init") == nullptr;
#else
    return false;
#endif
}

// Returns true if <root_path>/mods/ViceHook.dll exists on disk without VISE's
// vise_compat_vicehook_init export (e.g. VODKA/LarpCity external ViceHook).
inline bool has_external_mods_vicehook_on_disk(const std::filesystem::path& root_path) noexcept
{
#ifdef _WIN32
    if (root_path.empty())
        return false;
    try {
        std::error_code ec;
        const auto mods_dir = root_path / "mods";
        if (!std::filesystem::is_directory(mods_dir, ec) || ec)
            return false;

        std::filesystem::path found;
        const auto direct = mods_dir / "ViceHook.dll";
        ec.clear();
        if (std::filesystem::is_regular_file(direct, ec) && !ec) {
            found = direct;
        } else {
            ec.clear();
            for (std::filesystem::directory_iterator it(mods_dir, ec), end;
                 !ec && it != end; it.increment(ec)) {
                std::error_code st_ec;
                if (!std::filesystem::is_regular_file(it->status(st_ec)) || st_ec)
                    continue;
                const auto name = it->path().filename().string();
                if (detail::ascii_iequals(name.c_str(), "vicehook.dll")) {
                    found = it->path();
                    break;
                }
            }
        }
        if (found.empty())
            return false;

        bool imports_vh = false;
        bool exports_vise_bind = false;
        if (detail::inspect_pe64_vicehook_file(found, imports_vh, exports_vise_bind) &&
            exports_vise_bind) {
            return false;
        }
        return true;
    } catch (...) {
        return false;
    }
#else
    (void)root_path;
    return false;
#endif
}

// Returns true if any immediate non-symlink .asi plugin in plugins_dir imports ViceHook.dll.
inline bool any_asi_plugin_imports_vicehook(const std::filesystem::path& plugins_dir) noexcept
{
#ifdef _WIN32
    if (plugins_dir.empty())
        return false;
    try {
        std::error_code ec;
        if (!std::filesystem::is_directory(plugins_dir, ec) || ec)
            return false;
        for (std::filesystem::directory_iterator it(plugins_dir, ec), end;
             !ec && it != end; it.increment(ec)) {
            std::error_code st_ec;
            const auto sym_st = it->symlink_status(st_ec);
            if (st_ec || std::filesystem::is_symlink(sym_st) ||
                !std::filesystem::is_regular_file(sym_st)) {
                continue;
            }
            const auto ext = it->path().extension().string();
            if (!detail::ascii_iequals(ext.c_str(), ".asi"))
                continue;
            bool imports_vh = false;
            bool exports_vise_bind = false;
            if (detail::inspect_pe64_vicehook_file(it->path(), imports_vh, exports_vise_bind) &&
                imports_vh) {
                return true;
            }
        }
        return false;
    } catch (...) {
        return false;
    }
#else
    (void)plugins_dir;
    return false;
#endif
}

class ViceHookHostAttachment {
public:
    explicit ViceHookHostAttachment(vise::offline::Core& core) noexcept : core_(core) {}

    ~ViceHookHostAttachment() noexcept
    {
        detach();
    }

    ViceHookHostAttachment(const ViceHookHostAttachment&) = delete;
    ViceHookHostAttachment& operator=(const ViceHookHostAttachment&) = delete;

    // Attempts to load ViceHook.dll from an explicit path and bind it to Core.
    bool attach_from_path(const std::filesystem::path& dll_path) noexcept
    {
        detach();
        if (dll_path.empty() || is_external_vicehook_loaded_in_process())
            return false;

        try {
            auto module = std::make_unique<OfflineModule>(dll_path, false);
            if (!module->loaded())
                return false;

            const auto init_fn =
                module->symbol<vise_compat_vicehook_init_fn>("vise_compat_vicehook_init");
            const auto shutdown_fn =
                module->symbol<vise_compat_vicehook_shutdown_fn>("vise_compat_vicehook_shutdown");
            if (!init_fn)
                return false;

            set_native_exists_fn_ = module->symbol<vise_compat_vicehook_set_native_exists_fn>(
                "vise_compat_vicehook_set_native_exists");
            get_stats_fn_ = module->symbol<vise_compat_vicehook_get_stats_fn>(
                "vise_compat_vicehook_get_stats");

            auto session = std::make_unique<vise::offline::Core::Plugin>(core_);
            if (set_native_exists_fn_)
                set_native_exists_fn_(&ViceHookHostAttachment::query_native_exists, &core_);

            if (session->start(init_fn, shutdown_fn) != VISE_OK) {
                if (set_native_exists_fn_)
                    set_native_exists_fn_(nullptr, nullptr);
                set_native_exists_fn_ = nullptr;
                get_stats_fn_ = nullptr;
                return false;
            }

            module_ = std::move(module);
            session_ = std::move(session);
            attached_path_ = dll_path;
            return true;
        } catch (...) {
            detach();
            return false;
        }
    }

    // Searches candidate directories in priority order for ViceHook.dll and
    // attaches the first valid one found.
    bool attach_from_search_dirs(const std::vector<std::filesystem::path>& dirs) noexcept
    {
        std::error_code ec;
        for (const auto& dir : dirs) {
            if (dir.empty())
                continue;
            const auto candidate = dir / "ViceHook.dll";
            ec.clear();
            if (std::filesystem::is_regular_file(candidate, ec) && !ec) {
                if (attach_from_path(candidate))
                    return true;
            }
        }
        return false;
    }

    void detach() noexcept
    {
        if (session_) {
            session_->stop();
            session_.reset();
        }
        if (set_native_exists_fn_) {
            set_native_exists_fn_(nullptr, nullptr);
            set_native_exists_fn_ = nullptr;
        }
        get_stats_fn_ = nullptr;
        module_.reset();
        attached_path_.clear();
    }

    bool attached() const noexcept { return session_ != nullptr && module_ != nullptr; }

    const std::filesystem::path& path() const noexcept { return attached_path_; }

    bool query_stats(vise_vh_compat_stats_v1& out) const noexcept
    {
        if (!get_stats_fn_)
            return false;
        out = {};
        out.size = sizeof(out);
        return get_stats_fn_(&out) != 0;
    }

private:
    static int VISE_CALL query_native_exists(void* ctx, uint64_t hash) noexcept
    {
        const auto* core = static_cast<const vise::offline::Core*>(ctx);
        if (!core)
            return 0;
        const auto* registry = core->native_registry();
        return (registry && registry->contains(hash)) ? 1 : 0;
    }

    vise::offline::Core& core_;
    std::unique_ptr<OfflineModule> module_;
    std::unique_ptr<vise::offline::Core::Plugin> session_;
    vise_compat_vicehook_set_native_exists_fn set_native_exists_fn_ = nullptr;
    vise_compat_vicehook_get_stats_fn get_stats_fn_ = nullptr;
    std::filesystem::path attached_path_;
};

} // namespace vise::compat
