#include <vise/save_blob.hpp>

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <optional>
#include <set>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  ifdef _MSC_VER
#    include <intrin.h>
#    define VISE_SAVE_BLOB_CALLER() _ReturnAddress()
#  else
#    define VISE_SAVE_BLOB_CALLER() __builtin_return_address(0)
#  endif

#  include <array>
#  include <atomic>
#  include <cstdarg>
#  include <cstdio>
#  include <cstring>
#  include <unordered_map>

#  include "hook_memory.hpp"
#endif

namespace vise::core {

namespace {

// The first load after the game starts reads the same save up to three times
// (the last one ~20 s on); the same blobs again this soon are the same load.
// Once a payload was set it is a new load: carrying data the player reloaded
// away into later saves is worse than a script seeing one load too many.
constexpr std::uint64_t same_load_ms = 60000u;

struct Entry {
    std::string data;
    std::set<std::string> reported_deletes;
    bool present = false;
    bool known = false; // read for the current generation's load, or asked for before any
};

struct State {
    std::mutex mutex;
    std::map<std::string, Entry, std::less<>> entries;
    std::uint64_t generation = 0u;
    bool read_once = false;
    std::string last_read_container;
    std::uint64_t last_read_at = 0u;
    bool set_since_read = false;
    bool reading = false;
    SaveBlobLateReader late_reader = nullptr;
    SaveBlobLog log = nullptr;
};

State& state()
{
    static State instance;
    return instance;
}

// The entry for `name`, made when there is room; null otherwise. Under the mutex.
// A name first asked for after a load is read then from that load's container,
// so whether it is known is settled when it is made and holds for the whole
// generation. Not while the title reads a story save: that read decides.
// The reader runs under the mutex: the title's hooks take it only outside the
// runtime's own calls, so it never waits on a thread that holds the runtime.
Entry* entry_for(State& s, std::string_view name)
{
    const auto it = s.entries.find(name);
    if (it != s.entries.end())
        return &it->second;
    if (s.entries.size() >= save_blob_max_names)
        return nullptr;
    const auto [made_it, inserted] = s.entries.emplace(std::string(name), Entry{});
    (void)inserted;
    Entry& made = made_it->second;
    // No container to read from (no load yet, or a new game dropped it): the
    // name is empty and known, and a late read must not reopen the old save.
    made.known = s.generation == 0u || (!s.reading && s.last_read_container.empty());
    if (!made.known && !s.reading && s.late_reader && !s.last_read_container.empty()) {
        std::string read;
        const SaveBlobLateRead result = s.late_reader(s.last_read_container, made_it->first, read);
        if (result != SaveBlobLateRead::failed) {
            made.known = true;
            made.present = result == SaveBlobLateRead::found;
            if (made.present)
                made.data = std::move(read);
        }
    }
    return &made;
}

} // namespace

bool save_blob_name_ok(std::string_view name) noexcept
{
    if (name.empty() || name.size() > save_blob_max_name || name == "Save Game Data" ||
        name == "Save Game Header")
        return false;
    return std::all_of(name.begin(), name.end(),
                       [](char c) { return c >= 0x20 && c <= 0x7E; });
}

SaveBlobStatus save_blob_current(std::string_view name, std::uint64_t& generation,
                                 std::string& data, bool& present, bool& known)
{
    if (!save_blob_name_ok(name))
        return SaveBlobStatus::bad_name;
    State& s = state();
    std::lock_guard lock(s.mutex);
    Entry* const entry = entry_for(s, name);
    if (!entry)
        return SaveBlobStatus::too_many;
    generation = s.generation;
    data = entry->data;
    present = entry->present;
    known = entry->known;
    return SaveBlobStatus::ok;
}

SaveBlobStatus save_blob_set(std::string_view name, std::uint64_t generation, const void* data,
                             std::size_t size)
{
    if (!save_blob_name_ok(name))
        return SaveBlobStatus::bad_name;
    if (size > save_blob_max_bytes || (!data && size != 0u))
        return SaveBlobStatus::too_large;
    State& s = state();
    std::lock_guard lock(s.mutex);
    Entry* const entry = entry_for(s, name);
    if (!entry)
        return SaveBlobStatus::too_many;
    if (generation != s.generation || !entry->known || s.reading)
        return SaveBlobStatus::stale;
    entry->data.assign(static_cast<const char*>(data), size);
    entry->present = true;
    s.set_since_read = true;
    return SaveBlobStatus::ok;
}

namespace save_blob_state {

void set_late_reader(SaveBlobLateReader reader)
{
    State& s = state();
    std::lock_guard lock(s.mutex);
    s.late_reader = reader;
}

void set_log(SaveBlobLog log)
{
    State& s = state();
    std::lock_guard lock(s.mutex);
    s.log = log;
}

std::map<std::string, bool> names()
{
    State& s = state();
    std::lock_guard lock(s.mutex);
    std::map<std::string, bool> out;
    for (const auto& [name, entry] : s.entries)
        out.emplace(name, entry.known);
    return out;
}

void read_begins()
{
    State& s = state();
    std::lock_guard lock(s.mutex);
    s.reading = true;
}

void read_aborted()
{
    State& s = state();
    std::lock_guard lock(s.mutex);
    s.reading = false;
}

bool loaded(const std::string& container, const SaveBlobRead& read, std::uint64_t now_ms)
{
    State& s = state();
    std::lock_guard lock(s.mutex);
    s.reading = false;
    bool same_load = s.read_once && !s.set_since_read && container == s.last_read_container &&
                     now_ms - s.last_read_at < same_load_ms;
    // Nothing was set since the last read, so a known entry still holds what
    // that read gave. Names not known then are left out of the comparison.
    for (auto it = read.begin(); same_load && it != read.end(); ++it) {
        const auto entry = s.entries.find(it->first);
        if (entry == s.entries.end() || !entry->second.known)
            continue;
        same_load = entry->second.present == it->second.has_value() &&
                    (!it->second || entry->second.data == *it->second);
    }
    s.read_once = true;
    s.last_read_container = container;
    s.last_read_at = now_ms;
    if (same_load)
        return false;
    ++s.generation;
    s.set_since_read = false;
    for (auto& [name, entry] : s.entries) {
        const auto it = read.find(name);
        entry.reported_deletes.clear();
        entry.known = it != read.end();
        entry.present = entry.known && it->second.has_value();
        entry.data = entry.present ? *it->second : std::string{};
    }
    return true;
}

std::uint64_t to_write(std::map<std::string, std::string>& write, std::vector<std::string>& erase)
{
    State& s = state();
    std::lock_guard lock(s.mutex);
    for (const auto& [name, entry] : s.entries) {
        if (entry.present)
            write.emplace(name, entry.data);
        else if (entry.known)
            erase.push_back(name);
    }
    return s.generation;
}

// A successful delete only stages a change in one asynchronous update.
// Later saves (including retries) must still clear any old slot contents.
bool report_delete(std::uint64_t generation, const std::string& name, const std::string& container)
{
    State& s = state();
    std::lock_guard lock(s.mutex);
    const auto it = s.entries.find(name);
    return generation == s.generation && it != s.entries.end() && it->second.known &&
           !it->second.present && it->second.reported_deletes.insert(container).second;
}

std::uint64_t reset_for_new_game()
{
    State& s = state();
    std::lock_guard lock(s.mutex);
    ++s.generation;
    s.set_since_read = false;
    s.reading = false;
    s.last_read_container.clear();
    s.last_read_at = 0u;
    for (auto& [name, entry] : s.entries) {
        (void)name;
        entry.data.clear();
        entry.reported_deletes.clear();
        entry.present = false;
        entry.known = true;
    }
    if (s.log) {
        char line[96];
        std::snprintf(line, sizeof(line),
                      "save blob: playthrough reset; cleared blobs, generation %llu",
                      static_cast<unsigned long long>(s.generation));
        s.log(false, line);
    }
    return s.generation;
}

void reset()
{
    State& s = state();
    std::lock_guard lock(s.mutex);
    s.entries.clear();
    s.generation = 0u;
    s.read_once = false;
    s.last_read_container.clear();
    s.last_read_at = 0u;
    s.set_since_read = false;
    s.reading = false;
}

} // namespace save_blob_state

#ifdef _WIN32

namespace {

using HR = long;

// The game save provider and the interface id the 1.0.2.1 title asks for.
constexpr GUID provider_id = {0x704c3f58u, 0xe629u, 0x4cc2u,
                              {0xb1, 0x97, 0x30, 0x51, 0x1b, 0x99, 0x6f, 0xe2}};
constexpr GUID interface_id = {0x1bfff3afu, 0xf14au, 0x40a3u,
                               {0x8e, 0x35, 0x9a, 0xda, 0x90, 0x65, 0x93, 0xf9}};

constexpr std::size_t slot_close_provider = 0x30u / 8u;
constexpr std::size_t slot_create_container = 0x80u / 8u;
constexpr std::size_t slot_close_container = 0x88u / 8u;
constexpr std::size_t slot_read_blobs = 0xA0u / 8u;
constexpr std::size_t slot_read_async = 0xA8u / 8u;
constexpr std::size_t slot_create_update = 0xB8u / 8u;
constexpr std::size_t slot_close_update = 0xC0u / 8u;
constexpr std::size_t slot_write_blob = 0xC8u / 8u;
constexpr std::size_t slot_delete_blob = 0xD0u / 8u;
constexpr std::size_t slot_submit_async = 0xE0u / 8u;

constexpr char data_blob[] = "Save Game Data";
constexpr HR blob_not_found = static_cast<HR>(0x80830008u); // E_GS_BLOB_NOT_FOUND
constexpr char story_prefix[] = "SARC";

// Where a blob cannot be deleted, this is written in its place: one byte more
// than any payload may have, so that no payload, an empty one included, can be
// taken for it. Such saves may be loaded with another runner later, so every
// read knows it.
constexpr std::size_t delete_marker_bytes = save_blob_max_bytes + 1u;
constexpr std::string_view delete_marker_text = "VISE: deleted";

using CreateContainerFn = HR(__stdcall*)(void*, void*, const char*, void**);
using CloseFn = void(__stdcall*)(void*, void*);
using CloseProviderFn = void(__stdcall*)(void*, void*);
using ReadBlobsFn = HR(__stdcall*)(void*, void*, const char* const*, std::uint32_t*,
                                   std::size_t, std::uint8_t*);
using ReadAsyncFn = HR(__stdcall*)(void*, void*, const char* const*, std::uint32_t, void*);
using CreateUpdateFn = HR(__stdcall*)(void*, void*, const char*, void**);
using WriteBlobFn = HR(__stdcall*)(void*, void*, const char*, const std::uint8_t*,
                                   std::size_t);
using DeleteBlobFn = HR(__stdcall*)(void*, void*, const char*);
using SubmitAsyncFn = HR(__stdcall*)(void*, void*, void*);
using LoadLibraryExAFn = void*(__stdcall*)(const char*, void*, DWORD);
using GetModuleHandleAFn = void*(__stdcall*)(const char*);
using GetProcAddressFn = void*(__stdcall*)(void*, const char*);
using QueryApiImplFn = HR(__stdcall*)(const GUID*, const GUID*, void**);

CloseProviderFn g_close_provider = nullptr;
CreateContainerFn g_create_container = nullptr;
CloseFn g_close_container = nullptr;
ReadBlobsFn g_read_blobs = nullptr;
ReadAsyncFn g_read_async = nullptr;
CreateUpdateFn g_create_update = nullptr;
CloseFn g_close_update = nullptr;
WriteBlobFn g_write_blob = nullptr;
DeleteBlobFn g_delete_blob = nullptr;
SubmitAsyncFn g_submit_async = nullptr;

SaveBlobLog g_log = nullptr;
std::uint64_t g_image_base = 0u;
void* g_object = nullptr;
std::atomic<bool> g_installed{false};
std::atomic<std::uint64_t> g_story_writes{0};

struct Opened {
    std::string name;
    void* provider = nullptr;
};

// g_handles also guards g_load_provider while a late read uses it, so the
// title's close of that provider waits for the read.
std::mutex g_handles;
std::unordered_map<void*, Opened> g_containers;
struct Update {
    std::string name;
    bool wrote_story_data = false;
};
std::unordered_map<void*, Update> g_updates;
void* g_load_provider = nullptr; // the provider of the last story save read
std::uint64_t g_provider_close_seq = 0u;

void logf(bool warn, const char* format, ...)
{
    if (!g_log)
        return;
    char line[256];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    g_log(warn, line);
}

bool is_story(const std::string& name)
{
    return name.rfind(story_prefix, 0) == 0;
}

// The container's name; for a story save also remembers its provider for
// late reads.
std::string story_container(void* container)
{
    std::lock_guard lock(g_handles);
    const auto it = g_containers.find(container);
    if (it == g_containers.end() || !is_story(it->second.name))
        return {};
    g_load_provider = it->second.provider;
    return it->second.name;
}

bool peek_story_container(void* container, Opened& out, std::uint64_t& close_seq)
{
    std::lock_guard lock(g_handles);
    const auto it = g_containers.find(container);
    if (it == g_containers.end() || !is_story(it->second.name))
        return false;
    out = it->second;
    close_seq = g_provider_close_seq;
    return true;
}

void commit_load_provider(void* provider, std::uint64_t close_seq)
{
    std::lock_guard lock(g_handles);
    if (g_provider_close_seq == close_seq)
        g_load_provider = provider;
}

bool reads_data(const char* const* names, std::uint32_t count)
{
    if (!names || count == 0u)
        return true;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (names[i] && std::strcmp(names[i], data_blob) == 0)
            return true;
    }
    return false;
}

// One blob read from an open container, as the title reads its own. Only
// "not found" means the save has none.
SaveBlobLateRead read_one(void* self, void* container, const std::string& blob,
                          const std::string& from, std::vector<std::uint8_t>& buffer,
                          std::string& data)
{
    const char* names[] = {blob.c_str()};
    std::uint32_t count = 1u;
    const HR hr = g_read_blobs(self, container, names, &count, buffer.size(), buffer.data());
    if (hr == blob_not_found)
        return SaveBlobLateRead::absent;
    // The public API's blob entry: name, size (u32) at +8, data at +16.
    std::uint32_t size = 0u;
    const std::uint8_t* at = nullptr;
    if (hr >= 0 && count == 1u) {
        std::memcpy(&size, buffer.data() + 8u, sizeof(size));
        std::memcpy(&at, buffer.data() + 16u, sizeof(at));
    }
    if (at && size == delete_marker_bytes &&
        std::memcmp(at, delete_marker_text.data(), delete_marker_text.size()) == 0)
        return SaveBlobLateRead::absent;
    if (!at || size > save_blob_max_bytes) {
        logf(true, "save blob: %s not read from %s (hr 0x%08lX, %u bytes), kept as it is",
             blob.c_str(), from.c_str(), static_cast<unsigned long>(hr), size);
        return SaveBlobLateRead::failed;
    }
    data.assign(reinterpret_cast<const char*>(at), size);
    return SaveBlobLateRead::found;
}

std::size_t read_registered_blobs(void* self, void* container, const std::string& name,
                                  save_blob_state::SaveBlobRead& read)
{
    const auto wanted = save_blob_state::names();
    if (wanted.empty())
        return 0u;
    std::size_t found = 0u;
    std::vector<std::uint8_t> buffer(save_blob_max_bytes + 256u);
    for (const auto& [blob, known] : wanted) {
        (void)known;
        std::string data;
        switch (read_one(self, container, blob, name, buffer, data)) {
        case SaveBlobLateRead::absent:
            read.emplace(blob, std::nullopt);
            break;
        case SaveBlobLateRead::found:
            read.emplace(blob, std::move(data));
            ++found;
            break;
        case SaveBlobLateRead::failed:
            break;
        }
    }
    return found;
}

void finish_story_read(const std::string& name, const save_blob_state::SaveBlobRead& read,
                       std::size_t found, const char* how, void* caller)
{
    const auto from = reinterpret_cast<std::uint64_t>(caller);
    const bool fresh = save_blob_state::loaded(name, read, GetTickCount64());
    logf(false, "save blob: %s read by the title (%s, caller +0x%llX): %zu of ours, %s", name.c_str(),
         how, static_cast<unsigned long long>(from >= g_image_base ? from - g_image_base : from),
         found, fresh ? "new generation" : "same load");
}

// Reads the blob of every name asked for from the container the title just
// read a story save from. A name whose read failed is left out, so its blob
// in the save is neither written nor deleted.
void on_story_read(void* self, void* container, const std::string& name, const char* how,
                   void* caller)
{
    save_blob_state::read_begins();
    save_blob_state::SaveBlobRead read;
    const std::size_t found = read_registered_blobs(self, container, name, read);
    finish_story_read(name, read, found, how, caller);
}

// A name first asked for after a load: read from that load's container
// through a handle of our own, on the provider the title read it with.
SaveBlobLateRead late_read(const std::string& container, const std::string& blob, std::string& data)
{
    std::lock_guard lock(g_handles);
    if (!g_load_provider) {
        logf(true, "save blob: %s not read from %s (the title closed its save provider)", blob.c_str(),
             container.c_str());
        return SaveBlobLateRead::failed;
    }
    void* handle = nullptr;
    const HR hr = g_create_container(g_object, g_load_provider, container.c_str(), &handle);
    if (hr < 0 || !handle) {
        logf(true, "save blob: %s not read from %s (open hr 0x%08lX)", blob.c_str(), container.c_str(),
             static_cast<unsigned long>(hr));
        return SaveBlobLateRead::failed;
    }
    struct Closer {
        void* handle;
        ~Closer() { g_close_container(g_object, handle); }
    } closer{handle};
    std::vector<std::uint8_t> buffer(save_blob_max_bytes + 256u);
    const SaveBlobLateRead result = read_one(g_object, handle, blob, container, buffer, data);
    if (result != SaveBlobLateRead::failed)
        logf(false, "save blob: %s read late from %s: %s", blob.c_str(), container.c_str(),
             result == SaveBlobLateRead::found ? "found" : "none");
    return result;
}

void __stdcall close_provider(void* self, void* provider)
{
    {
        std::lock_guard lock(g_handles);
        ++g_provider_close_seq;
        if (g_load_provider == provider)
            g_load_provider = nullptr;
    }
    g_close_provider(self, provider);
}

HR __stdcall create_container(void* self, void* provider, const char* name, void** out)
{
    const HR hr = g_create_container(self, provider, name, out);
    if (hr >= 0 && out && *out && name) {
        std::lock_guard lock(g_handles);
        g_containers[*out] = Opened{name, provider};
    }
    return hr;
}

void __stdcall close_container(void* self, void* container)
{
    {
        std::lock_guard lock(g_handles);
        g_containers.erase(container);
    }
    g_close_container(self, container);
}

HR __stdcall read_blobs(void* self, void* container, const char* const* names,
                        std::uint32_t* count, std::size_t size, std::uint8_t* out)
{
    const std::uint32_t wanted = count ? *count : 0u;
    const HR hr = g_read_blobs(self, container, names, count, size, out);
    if (hr >= 0 && reads_data(names, wanted)) {
        const std::string name = story_container(container);
        if (!name.empty())
            on_story_read(self, container, name, "read_blobs", VISE_SAVE_BLOB_CALLER());
    }
    return hr;
}

HR __stdcall read_async(void* self, void* container, const char* const* names,
                        std::uint32_t count, void* block)
{
    void* const caller = VISE_SAVE_BLOB_CALLER();
    Opened opened{};
    std::uint64_t close_seq = 0u;
    const bool story =
        reads_data(names, count) && peek_story_container(container, opened, close_seq);
    save_blob_state::SaveBlobRead read;
    std::size_t found = 0u;
    if (story) {
        // Read scripts' blobs while the calling thread still owns `container`,
        // before g_read_async hands it to the async completion queue (which can
        // finish and close `container` before g_read_async returns).
        save_blob_state::read_begins();
        found = read_registered_blobs(self, container, opened.name, read);
    }
    const HR hr = g_read_async(self, container, names, count, block);
    if (story) {
        if (hr >= 0) {
            commit_load_provider(opened.provider, close_seq);
            finish_story_read(opened.name, read, found, "read_async", caller);
        } else {
            save_blob_state::read_aborted();
        }
    }
    return hr;
}

HR __stdcall create_update(void* self, void* container, const char* display, void** out)
{
    const HR hr = g_create_update(self, container, display, out);
    if (hr >= 0 && out && *out) {
        std::lock_guard lock(g_handles);
        const auto it = g_containers.find(container);
        if (it != g_containers.end())
            g_updates[*out] = {it->second.name, false};
    }
    return hr;
}

void __stdcall close_update(void* self, void* update)
{
    {
        std::lock_guard lock(g_handles);
        g_updates.erase(update);
    }
    g_close_update(self, update);
}

HR __stdcall write_blob(void* self, void* update, const char* blob,
                        const std::uint8_t* data, std::size_t size)
{
    const HR hr = g_write_blob(self, update, blob, data, size);
    if (hr >= 0 && blob && std::strcmp(blob, data_blob) == 0) {
        std::lock_guard lock(g_handles);
        const auto it = g_updates.find(update);
        if (it != g_updates.end() && is_story(it->second.name))
            it->second.wrote_story_data = true;
    }
    return hr;
}

HR __stdcall submit_async(void* self, void* update, void* block)
{
    std::string name;
    bool wrote_story_data = false;
    {
        std::lock_guard lock(g_handles);
        const auto it = g_updates.find(update);
        if (it != g_updates.end()) {
            name = it->second.name;
            wrote_story_data = it->second.wrote_story_data;
        }
    }
    if (is_story(name)) {
        std::map<std::string, std::string> write;
        std::vector<std::string> erase;
        const auto generation = save_blob_state::to_write(write, erase);
        // A failed write or delete leaves that save's blob as it was; the
        // title's own save goes on regardless.
        for (const auto& [blob, data] : write) {
            const HR hr = g_write_blob(self, update, blob.c_str(),
                                       reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
            logf(hr < 0, "save blob: %s into %s, %zu bytes (hr 0x%08lX)", blob.c_str(), name.c_str(),
                 data.size(), static_cast<unsigned long>(hr));
        }
        for (const auto& blob : erase) {
            const HR hr = g_delete_blob(self, update, blob.c_str());
            if (hr < 0 || save_blob_state::report_delete(generation, blob, name))
                logf(hr < 0, "save blob: %s delete %s for %s (hr 0x%08lX)", blob.c_str(),
                     hr < 0 ? "failed" : "queued", name.c_str(), static_cast<unsigned long>(hr));
        }
    }
    const HR hr = g_submit_async(self, update, block);
    if (hr >= 0 && wrote_story_data)
        g_story_writes.fetch_add(1, std::memory_order_relaxed);
    return hr;
}

// The table is the runtime's and stays for the process's life; the slots are
// never put back.
bool swap_slot(void** vtable, std::size_t slot, void* detour)
{
    DWORD old_protect = 0;
    if (!VirtualProtect(&vtable[slot], sizeof(void*), PAGE_READWRITE, &old_protect))
        return false;
    InterlockedExchangePointer(&vtable[slot], detour);
    DWORD ignored = 0;
    (void)VirtualProtect(&vtable[slot], sizeof(void*), old_protect, &ignored);
    return true;
}

bool plausible(const IMAGE_IMPORT_DESCRIPTOR& d, std::uint32_t image_size)
{
    return d.Name != 0u && d.Name < image_size && d.OriginalFirstThunk != 0u &&
           d.OriginalFirstThunk < image_size && d.FirstThunk != 0u && d.FirstThunk < image_size;
}

// True when `address` is in committed memory that may be executed.
bool executable(std::uint64_t address)
{
    MEMORY_BASIC_INFORMATION info{};
    if (address == 0u ||
        VirtualQuery(reinterpret_cast<const void*>(static_cast<uintptr_t>(address)), &info,
                     sizeof(info)) != sizeof(info) ||
        info.State != MEM_COMMIT || (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0u)
        return false;
    switch (info.Protect & 0xFFu) {
    case PAGE_EXECUTE:
    case PAGE_EXECUTE_READ:
    case PAGE_EXECUTE_READWRITE:
    case PAGE_EXECUTE_WRITECOPY:
        return true;
    default:
        return false;
    }
}

// An import of the title's by name: whether the import table lists it, and
// its address once the slot is bound.
struct Import {
    bool listed = false;
    void* address = nullptr; // null while the slot is unbound
};

// Until whoever maps the title binds a slot, it holds the same value as the
// lookup table: the address (RVA) of the import's name, which is no code. A
// slot is taken as bound only when it differs from that and points at code.
// The slot is read as volatile: another thread binds it.
Import find_in_descriptor(const std::uint8_t* base, std::uint32_t image_size,
                          const IMAGE_IMPORT_DESCRIPTOR& desc, const char* function)
{
    const auto* names = reinterpret_cast<const IMAGE_THUNK_DATA64*>(base + desc.OriginalFirstThunk);
    const auto* bound =
        reinterpret_cast<const volatile IMAGE_THUNK_DATA64*>(base + desc.FirstThunk);
    for (; names->u1.AddressOfData != 0u; ++names, ++bound) {
        if (IMAGE_SNAP_BY_ORDINAL64(names->u1.Ordinal) || names->u1.AddressOfData >= image_size)
            continue;
        const auto* by_name =
            reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
        if (std::strcmp(reinterpret_cast<const char*>(by_name->Name), function) != 0)
            continue;
        const std::uint64_t slot = bound->u1.Function;
        if (slot == names->u1.AddressOfData || !executable(slot))
            return {true, nullptr};
        return {true, reinterpret_cast<void*>(static_cast<uintptr_t>(slot))};
    }
    return {};
}

// An import by name, from the title's import table.
// larp maps the title with its import directory pointing at the table's
// empty terminator (it binds the slots itself), so an empty directory is
// read backwards from there.
Import find_import(std::uint64_t image_base, const char* function)
{
    const auto* base = reinterpret_cast<const std::uint8_t*>(static_cast<uintptr_t>(image_base));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return {};
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return {};
    const std::uint32_t image_size = nt->OptionalHeader.SizeOfImage;
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress == 0u || dir.VirtualAddress >= image_size)
        return {};
    const auto* first = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
    if (first->Name != 0u) {
        for (const auto* desc = first; plausible(*desc, image_size); ++desc) {
            if (const Import found = find_in_descriptor(base, image_size, *desc, function);
                found.listed)
                return found;
        }
        return {};
    }
    constexpr std::uint32_t max_descriptors = 1024u;
    for (std::uint32_t i = 1u; i <= max_descriptors &&
                               i * sizeof(IMAGE_IMPORT_DESCRIPTOR) <= dir.VirtualAddress;
         ++i) {
        const auto& desc = first[-static_cast<std::ptrdiff_t>(i)];
        if (!plausible(desc, image_size))
            break;
        if (const Import found = find_in_descriptor(base, image_size, desc, function);
            found.listed)
            return found;
    }
    return {};
}

} // namespace

#  if VISE_NEAR_HOOK_WIN64

namespace {

// A runner without the console runtime: it replaces the title's own small save
// functions (each only fetches the runtime's object and calls one slot of its
// table) by a jump to its own code. The detours above are put between the two.
// They expect the object as first argument, which such functions do not have:
// `from_title` adds it on the way in and `to_runner` drops it on the way out.
enum TitleFunction : std::size_t {
    tf_close_provider,
    tf_create_container,
    tf_close_container,
    tf_read_blobs,
    tf_read_async,
    tf_create_update,
    tf_close_update,
    tf_write_blob,
    tf_submit_async,
    tf_count,
};
static_assert(tf_count == save_blob_title_function_count);

constexpr std::size_t jump_len = 5u; // E9 rel32
constexpr std::size_t stub_len = 16u;
constexpr DWORD jump_poll_ms = 1u;
constexpr ULONGLONG jump_warn_ms = 5u * 60u * 1000u;

std::array<std::atomic<void*>, tf_count> g_runner{};
std::atomic<std::uint64_t> g_title_function_polls{0u};
int g_no_runtime = 0; // its address stands in for the runtime's object

template <TitleFunction Function, typename Fn>
Fn runner_function() noexcept
{
    return reinterpret_cast<Fn>(g_runner[Function].load(std::memory_order_acquire));
}

namespace to_runner {

void __stdcall close_provider(void*, void* provider)
{
    runner_function<tf_close_provider, void(__stdcall*)(void*)>()(provider);
}

HR __stdcall create_container(void*, void* provider, const char* name, void** out)
{
    return runner_function<tf_create_container, HR(__stdcall*)(void*, const char*, void**)>()(
        provider, name, out);
}

void __stdcall close_container(void*, void* container)
{
    runner_function<tf_close_container, void(__stdcall*)(void*)>()(container);
}

HR __stdcall read_blobs(void*, void* container, const char* const* names, std::uint32_t* count,
                        std::size_t size, std::uint8_t* out)
{
    return runner_function<tf_read_blobs, HR(__stdcall*)(void*, const char* const*, std::uint32_t*,
                                                         std::size_t, std::uint8_t*)>()(
        container, names, count, size, out);
}

HR __stdcall read_async(void*, void* container, const char* const* names, std::uint32_t count,
                        void* block)
{
    return runner_function<tf_read_async, HR(__stdcall*)(void*, const char* const*, std::uint32_t,
                                                         void*)>()(container, names, count, block);
}

HR __stdcall create_update(void*, void* container, const char* display, void** out)
{
    return runner_function<tf_create_update, HR(__stdcall*)(void*, const char*, void**)>()(
        container, display, out);
}

void __stdcall close_update(void*, void* update)
{
    runner_function<tf_close_update, void(__stdcall*)(void*)>()(update);
}

HR __stdcall write_blob(void*, void* update, const char* blob, const std::uint8_t* data,
                        std::size_t size)
{
    return runner_function<tf_write_blob, HR(__stdcall*)(void*, const char*, const std::uint8_t*,
                                                         std::size_t)>()(update, blob, data, size);
}

// The title never deletes a blob, so there is no function of the runner's for
// it. The marker takes the blob's place.
HR __stdcall delete_blob(void* self, void* update, const char* blob)
{
    static const auto marker = [] {
        std::array<std::uint8_t, delete_marker_bytes> bytes{};
        std::memcpy(bytes.data(), delete_marker_text.data(), delete_marker_text.size());
        return bytes;
    }();
    return write_blob(self, update, blob, marker.data(), marker.size());
}

HR __stdcall submit_async(void*, void* update, void* block)
{
    return runner_function<tf_submit_async, HR(__stdcall*)(void*, void*)>()(update, block);
}

} // namespace to_runner

namespace from_title {

void __stdcall close_provider(void* provider)
{
    core::close_provider(&g_no_runtime, provider);
}

HR __stdcall create_container(void* provider, const char* name, void** out)
{
    return core::create_container(&g_no_runtime, provider, name, out);
}

void __stdcall close_container(void* container)
{
    core::close_container(&g_no_runtime, container);
}

HR __stdcall read_blobs(void* container, const char* const* names, std::uint32_t* count,
                        std::size_t size, std::uint8_t* out)
{
    return core::read_blobs(&g_no_runtime, container, names, count, size, out);
}

HR __stdcall read_async(void* container, const char* const* names, std::uint32_t count, void* block)
{
    return core::read_async(&g_no_runtime, container, names, count, block);
}

HR __stdcall create_update(void* container, const char* display, void** out)
{
    return core::create_update(&g_no_runtime, container, display, out);
}

void __stdcall close_update(void* update)
{
    core::close_update(&g_no_runtime, update);
}

HR __stdcall write_blob(void* update, const char* blob, const std::uint8_t* data, std::size_t size)
{
    return core::write_blob(&g_no_runtime, update, blob, data, size);
}

HR __stdcall submit_async(void* update, void* block)
{
    return core::submit_async(&g_no_runtime, update, block);
}

} // namespace from_title

using JumpBytes = std::array<std::uint8_t, jump_len>;

using Jumps = std::array<JumpBytes, tf_count>;

// Whether a jump at `address` leads into `module`, straight or by one relay
// near it (jmp [rip+0] and the address).
bool leads_into(std::uintptr_t address, const JumpBytes& jump, HMODULE module) noexcept
{
    constexpr std::array<std::uint8_t, 6> relay_jump = {0xFFu, 0x25u, 0u, 0u, 0u, 0u};
    constexpr std::size_t relay_len = relay_jump.size() + sizeof(std::uint64_t);
    std::uint64_t to = hook_memory::rel32_target(address + jump_len, jump.data() + 1u);
    if (!executable(to) || !executable(to + relay_len - 1u))
        return false;
    const auto* const code = reinterpret_cast<const std::uint8_t*>(static_cast<uintptr_t>(to));
    if (std::memcmp(code, relay_jump.data(), relay_jump.size()) == 0) {
        std::memcpy(&to, code + relay_jump.size(), sizeof(to));
        if (!executable(to))
            return false;
    }
    HMODULE owner = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                  GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              reinterpret_cast<LPCWSTR>(static_cast<uintptr_t>(to)), &owner) &&
           owner == module;
}

// Whether the function at `address` begins with a jump into `module`. A jump's
// first byte may be there before its destination, for any length of time: until
// then the title's own bytes stand for the destination, and lead elsewhere.
bool read_jump(std::uintptr_t address, HMODULE module, JumpBytes& out) noexcept
{
    const auto* const at = reinterpret_cast<const volatile std::uint8_t*>(address);
    for (std::size_t b = 0; b < jump_len; ++b)
        out[b] = at[b];
    return out[0] == 0xE9u && leads_into(address, out, module);
}

// The addresses of the functions that do not lead into the runner yet.
void log_missing_jumps(const SaveBlobTitleFunctions& rvas, const std::array<bool, tf_count>& there)
{
    char list[tf_count * 12u + 1u]{};
    std::size_t used = 0u;
    for (std::size_t i = 0; i < tf_count; ++i) {
        if (!there[i])
            used += static_cast<std::size_t>(
                std::snprintf(list + used, sizeof(list) - used, " +0x%08X", rvas[i]));
    }
    logf(true, "save blob: still waiting for the runner's save functions, not replaced yet:%s", list);
}

// Points the runner's jumps at `detours`, or back at the runner's code when
// one of them cannot be changed.
const char* redirect_jumps(std::uint64_t image_base, const SaveBlobTitleFunctions& rvas,
                           const Jumps& before) noexcept
{
    const std::array<void*, tf_count> detours = {
        reinterpret_cast<void*>(&from_title::close_provider),
        reinterpret_cast<void*>(&from_title::create_container),
        reinterpret_cast<void*>(&from_title::close_container),
        reinterpret_cast<void*>(&from_title::read_blobs),
        reinterpret_cast<void*>(&from_title::read_async),
        reinterpret_cast<void*>(&from_title::create_update),
        reinterpret_cast<void*>(&from_title::close_update),
        reinterpret_cast<void*>(&from_title::write_blob),
        reinterpret_cast<void*>(&from_title::submit_async),
    };
    hook_memory::ExecutableBlock stubs(static_cast<uintptr_t>(image_base + rvas[0]));
    if (!stubs.data())
        return "no free memory near the title's save functions";

    Jumps after{};
    for (std::size_t i = 0; i < tf_count; ++i) {
        const auto address = static_cast<uintptr_t>(image_base + rvas[i]);
        g_runner[i].store(reinterpret_cast<void*>(hook_memory::rel32_target(
                              address + jump_len, before[i].data() + 1u)),
                          std::memory_order_release);
        std::uint8_t* const stub = stubs.data() + i * stub_len;
        hook_memory::write_abs_jmp64(stub, reinterpret_cast<uintptr_t>(detours[i]));
        std::int32_t displacement = 0;
        if (!hook_memory::rel32(address + jump_len, reinterpret_cast<uintptr_t>(stub),
                                displacement))
            return "a title save function is out of the stubs' range";
        after[i] = before[i];
        std::memcpy(after[i].data() + 1u, &displacement, sizeof(displacement));
    }
    if (!stubs.make_executable())
        return "the title's save function stubs could not be made executable";

    std::size_t changed = 0;
    for (; changed < tf_count; ++changed) {
        auto* const site =
            reinterpret_cast<std::uint8_t*>(static_cast<uintptr_t>(image_base + rvas[changed]));
        if (!hook_memory::patch_code(site, before[changed], 1u,
                                     std::span(after[changed]).subspan(1u))
                 .committed)
            break;
    }
    // From here on a thread may be in a stub, whatever happens next.
    stubs.retain();
    if (changed == tf_count)
        return nullptr;
    for (std::size_t i = 0; i < changed; ++i) {
        auto* const site =
            reinterpret_cast<std::uint8_t*>(static_cast<uintptr_t>(image_base + rvas[i]));
        (void)hook_memory::patch_code(site, after[i], 1u, std::span(before[i]).subspan(1u));
    }
    return "a title save function could not be changed";
}

struct TitleFunctionsJob {
    std::uint64_t image_base = 0u;
    HMODULE runner = nullptr;
    SaveBlobTitleFunctions rvas{};
};
TitleFunctionsJob g_title_functions;

// The runner replaces the functions once it has compiled the title's shaders,
// which can take minutes, and starts the title right after that. The title
// reads its first story save much later, behind its loading screens.
DWORD WINAPI title_functions_thread(void*)
{
    const auto& [image_base, runner, rvas] = g_title_functions;
    Jumps jumps{};
    ULONGLONG warn_at = GetTickCount64() + jump_warn_ms;
    for (;;) {
        std::array<bool, tf_count> there{};
        for (std::size_t i = 0; i < tf_count; ++i)
            there[i] = read_jump(static_cast<uintptr_t>(image_base + rvas[i]), runner, jumps[i]);
        const bool all = std::all_of(there.begin(), there.end(), [](bool t) { return t; });
        if (!all && GetTickCount64() >= warn_at) {
            log_missing_jumps(rvas, there);
            warn_at = GetTickCount64() + jump_warn_ms;
        }
        g_title_function_polls.fetch_add(1u, std::memory_order_release);
        if (all)
            break;
        Sleep(jump_poll_ms);
    }
    if (const char* refused = redirect_jumps(image_base, rvas, jumps)) {
        logf(true, "save blob: not installed over the runner's save functions: %s", refused);
        return 0u;
    }
    save_blob_state::set_late_reader(&late_read);
    save_blob_state::set_log(g_log);
    g_installed.store(true);
    logf(false, "save blob: installed over the runner's save functions");
    return 0u;
}

} // namespace

const char* install_save_blob_over_title_functions(std::uint64_t image_base,
                                                   const SaveBlobTitleFunctions& rvas,
                                                   void* runner_module, SaveBlobLog log) noexcept
{
    if (!runner_module)
        return "the runner's module is not loaded";
    static std::atomic<bool> started{false};
    if (g_installed.load() || started.exchange(true))
        return "already installed";
    g_log = log;
    g_image_base = image_base;
    g_object = &g_no_runtime;
    g_close_provider = &to_runner::close_provider;
    g_create_container = &to_runner::create_container;
    g_close_container = &to_runner::close_container;
    g_read_blobs = &to_runner::read_blobs;
    g_read_async = &to_runner::read_async;
    g_create_update = &to_runner::create_update;
    g_close_update = &to_runner::close_update;
    g_write_blob = &to_runner::write_blob;
    g_delete_blob = &to_runner::delete_blob;
    g_submit_async = &to_runner::submit_async;
    g_title_functions = {image_base, static_cast<HMODULE>(runner_module), rvas};

    // The detours stay for the process's life, and so must the module.
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCWSTR>(&title_functions_thread), &self))
        return "the module could not be kept loaded";
    const HANDLE thread = CreateThread(nullptr, 0u, &title_functions_thread, nullptr, 0u, nullptr);
    if (!thread)
        return "no thread to wait for the runner's save functions";
    CloseHandle(thread);
    return nullptr;
}

std::uint64_t save_blob_title_function_polls() noexcept
{
    return g_title_function_polls.load(std::memory_order_acquire);
}

#  else

std::uint64_t save_blob_title_function_polls() noexcept
{
    return 0u;
}

const char* install_save_blob_over_title_functions(std::uint64_t, const SaveBlobTitleFunctions&,
                                                   void*, SaveBlobLog) noexcept
{
    return "the title's save functions can only be changed on Windows x64";
}

#  endif

const char* install_save_blob(std::uint64_t image_base, SaveBlobLog log,
                              std::uint32_t import_wait_ms) noexcept
{
    if (g_installed.load())
        return "already installed";
    g_log = log;
    g_image_base = image_base;
    // A runner that maps the title itself may bind its imports after VISE
    // starts (Jaxe does, about a second later): wait for both slots rather
    // than call into one that is not code yet.
    Import load_import = find_import(image_base, "LoadLibraryExA");
    Import proc_import = find_import(image_base, "GetProcAddress");
    if (!load_import.listed || !proc_import.listed)
        return "LoadLibraryExA/GetProcAddress not in the title's imports";
    const ULONGLONG wait_start = GetTickCount64();
    while (!load_import.address || !proc_import.address) {
        if (GetTickCount64() - wait_start >= import_wait_ms)
            return "the title's LoadLibraryExA/GetProcAddress imports are not bound";
        Sleep(10u);
        load_import = find_import(image_base, "LoadLibraryExA");
        proc_import = find_import(image_base, "GetProcAddress");
    }
    const auto load = reinterpret_cast<LoadLibraryExAFn>(load_import.address);
    const auto proc = reinterpret_cast<GetProcAddressFn>(proc_import.address);
    // Prefer the title's GetModuleHandleA when bound so we avoid invoking
    // LoadLibraryExA("xgameruntime.dll") from VISE's background boot thread if
    // the runner already mapped xgameruntime.dll (issue #272).
    void* runtime = nullptr;
    const Import mod_import = find_import(image_base, "GetModuleHandleA");
    if (mod_import.address) {
        const auto get_mod = reinterpret_cast<GetModuleHandleAFn>(mod_import.address);
        runtime = get_mod("xgameruntime.dll");
    }
    if (!runtime)
        runtime = load("xgameruntime.dll", nullptr, 0u);
    if (!runtime)
        return "xgameruntime.dll did not load through the title's loader";
    const auto query = reinterpret_cast<QueryApiImplFn>(proc(runtime, "QueryApiImpl"));
    if (!query)
        return "QueryApiImpl not found";
    void* object = nullptr;
    if (query(&provider_id, &interface_id, &object) < 0 || !object)
        return "the runtime has no game save object for this interface id";
    void** vtable = *reinterpret_cast<void***>(object);
    if (!vtable || !vtable[slot_write_blob] || !vtable[slot_delete_blob])
        return "game save method table incomplete";
    g_object = object;
    g_write_blob = reinterpret_cast<WriteBlobFn>(vtable[slot_write_blob]);
    g_delete_blob = reinterpret_cast<DeleteBlobFn>(vtable[slot_delete_blob]);
    // Originals are set before each slot swaps, as the detours call them.
    g_close_provider = reinterpret_cast<CloseProviderFn>(vtable[slot_close_provider]);
    g_create_container = reinterpret_cast<CreateContainerFn>(vtable[slot_create_container]);
    g_close_container = reinterpret_cast<CloseFn>(vtable[slot_close_container]);
    g_read_blobs = reinterpret_cast<ReadBlobsFn>(vtable[slot_read_blobs]);
    g_read_async = reinterpret_cast<ReadAsyncFn>(vtable[slot_read_async]);
    g_create_update = reinterpret_cast<CreateUpdateFn>(vtable[slot_create_update]);
    g_close_update = reinterpret_cast<CloseFn>(vtable[slot_close_update]);
    g_submit_async = reinterpret_cast<SubmitAsyncFn>(vtable[slot_submit_async]);

    const std::array<std::pair<std::size_t, void*>, 9> slots = {{
        {slot_close_provider, reinterpret_cast<void*>(&close_provider)},
        {slot_create_container, reinterpret_cast<void*>(&create_container)},
        {slot_close_container, reinterpret_cast<void*>(&close_container)},
        {slot_create_update, reinterpret_cast<void*>(&create_update)},
        {slot_close_update, reinterpret_cast<void*>(&close_update)},
        {slot_read_blobs, reinterpret_cast<void*>(&read_blobs)},
        {slot_read_async, reinterpret_cast<void*>(&read_async)},
        {slot_write_blob, reinterpret_cast<void*>(&write_blob)},
        {slot_submit_async, reinterpret_cast<void*>(&submit_async)},
    }};
    std::size_t swapped = 0;
    for (; swapped < slots.size(); ++swapped) {
        if (!swap_slot(vtable, slots[swapped].first, slots[swapped].second))
            break;
    }
    if (swapped != slots.size()) {
        const std::array<void*, 9> originals = {
            reinterpret_cast<void*>(g_close_provider), reinterpret_cast<void*>(g_create_container),
            reinterpret_cast<void*>(g_close_container), reinterpret_cast<void*>(g_create_update),
            reinterpret_cast<void*>(g_close_update), reinterpret_cast<void*>(g_read_blobs),
            reinterpret_cast<void*>(g_read_async), reinterpret_cast<void*>(g_write_blob),
            reinterpret_cast<void*>(g_submit_async)};
        for (std::size_t i = 0; i < swapped; ++i)
            (void)swap_slot(vtable, slots[i].first, originals[i]);
        return "a game save slot could not be swapped";
    }
    save_blob_state::set_late_reader(&late_read);
    save_blob_state::set_log(log);
    g_installed.store(true);
    return nullptr;
}

bool save_blob_installed() noexcept
{
    return g_installed.load();
}

std::uint64_t save_blob_story_write_count() noexcept
{
    return g_story_writes.load(std::memory_order_relaxed);
}

#else

const char* install_save_blob(std::uint64_t, SaveBlobLog, std::uint32_t) noexcept
{
    return "the game save API is Windows only";
}

std::uint64_t save_blob_title_function_polls() noexcept
{
    return 0u;
}

const char* install_save_blob_over_title_functions(std::uint64_t, const SaveBlobTitleFunctions&,
                                                   void*, SaveBlobLog) noexcept
{
    return "the game save API is Windows only";
}

bool save_blob_installed() noexcept
{
    return false;
}

std::uint64_t save_blob_story_write_count() noexcept
{
    return 0;
}

#endif

} // namespace vise::core
