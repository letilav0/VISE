// install_save_blob_over_title_functions on a made-up title: nine functions
// that a runner replaces by jumps to its own code some time after VISE starts.
// (A test program of its own: save_blob installs once per process.)
#include <vise/save_blob.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <string>
#include <thread>

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

using namespace vise::core;

namespace {

int g_failures = 0;

#define CHECK(expr)                                                                       \
    do {                                                                                  \
        if (!(expr)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
            ++g_failures;                                                                 \
        }                                                                                 \
    } while (0)

using HR = std::int32_t;
constexpr HR not_found = static_cast<HR>(0x80830008u);

// ---- The runner's side: a save is a map of blobs. No function gets an object.

struct Save {
    std::map<std::string, std::string> blobs;
};
struct Update {
    Save* save = nullptr;
    std::map<std::string, std::string> writes;
};
std::map<std::string, Save> g_saves;
int g_closed_providers = 0;
int g_closed_containers = 0;
int g_closed_updates = 0;
void* const g_provider = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0xCAFE0001u));

void __stdcall runner_close_provider(void* provider)
{
    CHECK(provider == g_provider);
    ++g_closed_providers;
}

HR __stdcall runner_create_container(void* provider, const char* name, void** out)
{
    CHECK(provider == g_provider);
    *out = &g_saves[name];
    return 0;
}

void __stdcall runner_close_container(void*)
{
    ++g_closed_containers;
}

HR __stdcall runner_read_blobs(void* container, const char* const* names, std::uint32_t* count,
                               std::size_t size, std::uint8_t* out)
{
    auto& blobs = static_cast<Save*>(container)->blobs;
    const auto it = blobs.find(names[0]);
    if (*count != 1u || it == blobs.end())
        return not_found;
    if (size < 24u + it->second.size())
        return static_cast<HR>(0x8007007Au);
    std::memset(out, 0, 24u);
    std::uint8_t* const payload = out + 24u;
    std::memcpy(payload, it->second.data(), it->second.size());
    const auto bytes = static_cast<std::uint32_t>(it->second.size());
    std::memcpy(out + 8u, &bytes, sizeof(bytes));
    std::memcpy(out + 16u, &payload, sizeof(payload));
    return 0;
}

HR __stdcall runner_read_async(void* container, const char* const* names, std::uint32_t count,
                               void* block)
{
    CHECK(container != nullptr && count == 1u && std::strcmp(names[0], "Save Game Data") == 0);
    CHECK(block == &g_saves);
    return 0;
}

HR __stdcall runner_create_update(void* container, const char*, void** out)
{
    *out = new Update{static_cast<Save*>(container), {}};
    return 0;
}

void __stdcall runner_close_update(void* update)
{
    delete static_cast<Update*>(update);
    ++g_closed_updates;
}

HR __stdcall runner_write_blob(void* update, const char* blob, const std::uint8_t* data,
                               std::size_t size)
{
    static_cast<Update*>(update)->writes[blob] =
        std::string(reinterpret_cast<const char*>(data), size);
    return 0;
}

HR __stdcall runner_submit_async(void* update, void* block)
{
    CHECK(block == &g_saves);
    auto* const u = static_cast<Update*>(update);
    for (const auto& [name, data] : u->writes)
        u->save->blobs[name] = data;
    return 0;
}

void* const g_runner_functions[] = {
    reinterpret_cast<void*>(&runner_close_provider),
    reinterpret_cast<void*>(&runner_create_container),
    reinterpret_cast<void*>(&runner_close_container),
    reinterpret_cast<void*>(&runner_read_blobs),
    reinterpret_cast<void*>(&runner_read_async),
    reinterpret_cast<void*>(&runner_create_update),
    reinterpret_cast<void*>(&runner_close_update),
    reinterpret_cast<void*>(&runner_write_blob),
    reinterpret_cast<void*>(&runner_submit_async),
};
static_assert(std::size(g_runner_functions) == save_blob_title_function_count);

// ---- The title: one page of functions, and the runner's stubs in the next.

struct Title {
    std::uint8_t* image = nullptr;
    // One call crosses an aligned 8-byte word, as some of the title's do.
    SaveBlobTitleFunctions rvas{0x000u, 0x100u, 0x204u, 0x300u, 0x405u,
                                0x500u, 0x603u, 0x700u, 0x800u};

    Title()
    {
        image = static_cast<std::uint8_t*>(
            VirtualAlloc(nullptr, 0x2000u, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
        if (image)
            std::memset(image, 0xCC, 0x1000u);
    }

    // As the runner does it: the opcode first, over the title's own bytes.
    void begin_to_replace(std::size_t index) const
    {
        *const_cast<volatile std::uint8_t*>(image + rvas[index]) = 0xE9u;
    }

    void aim(std::size_t index, const std::uint8_t* to) const
    {
        std::uint8_t* const at = image + rvas[index];
        const auto displacement = static_cast<std::int32_t>(to - (at + 5u));
        std::memcpy(at + 1u, &displacement, sizeof(displacement));
        FlushInstructionCache(GetCurrentProcess(), image, 0x2000u);
    }

    void replace(std::size_t index) const
    {
        std::uint8_t* const stub = image + 0x1000u + index * 16u;
        const std::uint8_t jump_abs[6] = {0xFFu, 0x25u};
        std::memcpy(stub, jump_abs, sizeof(jump_abs));
        std::memcpy(stub + 6u, &g_runner_functions[index], sizeof(void*));
        begin_to_replace(index);
        aim(index, stub);
    }

    template <typename Fn>
    Fn at(std::size_t index) const
    {
        return reinterpret_cast<Fn>(image + rvas[index]);
    }
};

void load(const Title& title, const char* name)
{
    void* container = nullptr;
    CHECK(title.at<HR(__stdcall*)(void*, const char*, void**)>(1u)(g_provider, name, &container) == 0);
    const char* names[] = {"Save Game Data"};
    CHECK(title.at<HR(__stdcall*)(void*, const char* const*, std::uint32_t, void*)>(4u)(
              container, names, 1u, &g_saves) == 0);
    title.at<void(__stdcall*)(void*)>(2u)(container);
}

void save(const Title& title, const char* name)
{
    void* container = nullptr;
    void* update = nullptr;
    CHECK(title.at<HR(__stdcall*)(void*, const char*, void**)>(1u)(g_provider, name, &container) == 0);
    CHECK(title.at<HR(__stdcall*)(void*, const char*, void**)>(5u)(container, "Story", &update) == 0);
    const std::uint8_t data[] = {1u, 2u, 3u};
    CHECK(title.at<HR(__stdcall*)(void*, const char*, const std::uint8_t*, std::size_t)>(7u)(
              update, "Save Game Data", data, sizeof(data)) == 0);
    CHECK(title.at<HR(__stdcall*)(void*, void*)>(8u)(update, &g_saves) == 0);
    title.at<void(__stdcall*)(void*)>(6u)(update);
    title.at<void(__stdcall*)(void*)>(2u)(container);
}

struct Got {
    std::uint64_t generation = 0u;
    std::string data;
    bool present = false;
    bool known = false;
};

Got get(const char* name)
{
    Got got;
    CHECK(save_blob_current(name, got.generation, got.data, got.present, got.known) ==
          SaveBlobStatus::ok);
    return got;
}

// Waits until the installing thread has begun and ended a look at all the
// functions since the call: the first look that ends may have begun before it.
bool looked_at_everything()
{
    const std::uint64_t enough = save_blob_title_function_polls() + 2u;
    for (int i = 0; i < 3000 && save_blob_title_function_polls() < enough; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return save_blob_title_function_polls() >= enough;
}

void test_over_title_functions()
{
    const Title title;
    CHECK(title.image != nullptr);
    if (!title.image)
        return;
    const auto base = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(title.image));

    void* const runner = GetModuleHandleW(nullptr);
    CHECK(install_save_blob_over_title_functions(base, title.rvas, nullptr, nullptr) != nullptr);
    CHECK(install_save_blob_over_title_functions(base, title.rvas, runner, nullptr) == nullptr);
    CHECK(install_save_blob_over_title_functions(base, title.rvas, runner, nullptr) != nullptr);

    // Nothing is touched until the runner has replaced all of them.
    for (std::size_t i = 0; i + 1u < title.rvas.size(); ++i)
        title.replace(i);
    CHECK(looked_at_everything());
    CHECK(!save_blob_installed());
    // The runner stops after the last jump's opcode: what follows is no
    // destination yet, however long it stays the same.
    const std::size_t last = title.rvas.size() - 1u;
    title.begin_to_replace(last);
    CHECK(looked_at_everything());
    CHECK(!save_blob_installed());
    CHECK(title.image[title.rvas[last] + 1u] == 0xCCu);
    // Nor is code that is not the runner's.
    title.aim(last, title.image + 0x900u);
    CHECK(looked_at_everything());
    CHECK(!save_blob_installed());
    title.replace(last);
    for (int i = 0; i < 1000 && !save_blob_installed(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(save_blob_installed());
    if (!save_blob_installed())
        return;

    // A script's blob goes into the story save, and comes back from it.
    g_saves["SARC0001"].blobs["Save Game Data"] = "title";
    CHECK(!get("mod").present);
    load(title, "SARC0001");
    Got got = get("mod");
    CHECK(got.known && !got.present);
    CHECK(save_blob_set("mod", got.generation, "hello", 5u) == SaveBlobStatus::ok);
    const auto written_before = save_blob_story_write_count();
    save(title, "SARC0002");
    CHECK(save_blob_story_write_count() == written_before + 1u);
    CHECK(g_saves["SARC0002"].blobs["mod"] == "hello");
    CHECK(g_saves["SARC0002"].blobs["Save Game Data"] == std::string("\1\2\3"));
    load(title, "SARC0001");
    CHECK(!get("mod").present);
    load(title, "SARC0002");
    CHECK(get("mod").data == "hello");

    // The title's own read of one blob gets the runner's answer.
    std::uint8_t buffer[256]{};
    const char* names[] = {"Save Game Data"};
    std::uint32_t count = 1u;
    CHECK(title.at<HR(__stdcall*)(void*, const char* const*, std::uint32_t*, std::size_t,
                                  std::uint8_t*)>(3u)(&g_saves["SARC0002"], names, &count,
                                                      sizeof(buffer), buffer) == 0);
    CHECK(count == 1u && buffer[24] == 1u);

    // A name first asked for after the load is read late, through the runner.
    g_saves["SARC0002"].blobs["late"] = "found";
    CHECK(get("late").data == "found");

    // An empty payload is a payload: it comes back as one.
    got = get("mod");
    CHECK(save_blob_set("mod", got.generation, "", 0u) == SaveBlobStatus::ok);
    save(title, "SARC0003");
    CHECK(g_saves["SARC0003"].blobs.count("mod") == 1u);
    CHECK(g_saves["SARC0003"].blobs["mod"].empty());
    load(title, "SARC0001");
    CHECK(!get("mod").present);
    load(title, "SARC0003");
    got = get("mod");
    CHECK(got.known && got.present && got.data.empty());

    // So is the longest one, which is one byte shorter than the delete marker.
    const std::string longest(save_blob_max_bytes, 'x');
    CHECK(save_blob_set("mod", got.generation, longest.data(), longest.size()) ==
          SaveBlobStatus::ok);
    save(title, "SARC0003");
    load(title, "SARC0001");
    load(title, "SARC0003");
    got = get("mod");
    CHECK(got.known && got.present && got.data == longest);

    // A new game drops the blobs, and a save over the old slot marks them as
    // deleted there. A marked blob reads as none.
    (void)save_blob_state::reset_for_new_game();
    save(title, "SARC0002");
    CHECK(g_saves["SARC0002"].blobs["mod"].size() > save_blob_max_bytes);
    load(title, "SARC0002");
    got = get("mod");
    CHECK(got.known && !got.present);

    // Other containers are left alone.
    save(title, "PROFILE");
    CHECK(g_saves["PROFILE"].blobs.size() == 1u);

    title.at<void(__stdcall*)(void*)>(0u)(g_provider);
    CHECK(g_closed_providers == 1);
    CHECK(g_closed_updates == 5);
    CHECK(g_closed_containers >= 8);
}

} // namespace

int main()
{
    test_over_title_functions();
    std::printf("[%s] over_title_functions\n", g_failures == 0 ? "PASS" : "FAIL");
    return g_failures == 0 ? 0 : 1;
}
