#include <vise/save_blob.hpp>

#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>
#include <string>
#include <vector>

using namespace vise::core;

namespace {

#define CHECK(expr)                                                                   \
    do {                                                                              \
        if (!(expr)) {                                                                \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
            return false;                                                             \
        }                                                                             \
    } while (0)

struct Got {
    SaveBlobStatus status = SaveBlobStatus::ok;
    std::uint64_t generation = 0u;
    std::string data{};
    bool present = false;
    bool known = false;
};

Got get(const char* name)
{
    Got got;
    got.status = save_blob_current(name, got.generation, got.data, got.present, got.known);
    return got;
}

SaveBlobStatus set(const char* name, std::uint64_t generation, const std::string& data)
{
    return save_blob_set(name, generation, data.data(), data.size());
}

// Starts each test with no late reader, or the fake below.
void fresh(SaveBlobLateReader reader = nullptr)
{
    save_blob_state::reset();
    save_blob_state::set_late_reader(reader);
}

struct Fake {
    SaveBlobLateRead result = SaveBlobLateRead::found;
    std::string data{};
    int calls = 0;
    std::string container{};
    std::string name{};
};
Fake fake;

SaveBlobLateRead fake_reader(const std::string& container, const std::string& name, std::string& data)
{
    ++fake.calls;
    fake.container = container;
    fake.name = name;
    data = fake.data;
    return fake.result;
}

void with_fake(SaveBlobLateRead result, std::string data = {})
{
    fake = Fake{};
    fake.result = result;
    fake.data = std::move(data);
    fresh(&fake_reader);
}

bool test_names()
{
    fresh();
    CHECK(save_blob_name_ok("Ober Stats"));
    CHECK(!save_blob_name_ok(""));
    CHECK(!save_blob_name_ok("Save Game Data"));
    CHECK(!save_blob_name_ok("Save Game Header"));
    CHECK(!save_blob_name_ok("tab\there"));
    CHECK(!save_blob_name_ok(std::string(65, 'x')));
    CHECK(save_blob_name_ok(std::string(64, 'x')));
    CHECK(get("Save Game Data").status == SaveBlobStatus::bad_name);
    for (int i = 0; i < 16; ++i)
        CHECK(get(("mod " + std::to_string(i)).c_str()).status == SaveBlobStatus::ok);
    CHECK(get("one too many").status == SaveBlobStatus::too_many);
    CHECK(get("mod 3").status == SaveBlobStatus::ok);
    return true;
}

bool test_load_set_save()
{
    fresh();
    Got got = get("stats");
    CHECK(got.status == SaveBlobStatus::ok && got.generation == 0u && !got.present);
    // Before any load: set and saved.
    CHECK(set("stats", 0u, "v0") == SaveBlobStatus::ok);
    CHECK(set("stats", 0u, std::string(4097, 'x')) == SaveBlobStatus::too_large);
    std::map<std::string, std::string> write;
    std::vector<std::string> erase;
    save_blob_state::to_write(write, erase);
    CHECK(write.size() == 1u && write["stats"] == "v0" && erase.empty());

    // A load of a save with our blob: a new generation with its payload.
    CHECK(save_blob_state::loaded("SARC0001", {{"stats", "v1"}}, 100000u));
    got = get("stats");
    CHECK(got.generation == 1u && got.present && got.data == "v1");
    CHECK(set("stats", 0u, "old") == SaveBlobStatus::stale);

    // The same blobs read again soon, nothing set since: the same load.
    CHECK(!save_blob_state::loaded("SARC0001", {{"stats", "v1"}}, 110000u));
    CHECK(get("stats").generation == 1u && get("stats").data == "v1");

    // Once a payload was set, the same save read again is a reload: its
    // payload comes back.
    CHECK(set("stats", 1u, "v2") == SaveBlobStatus::ok);
    CHECK(save_blob_state::loaded("SARC0001", {{"stats", "v1"}}, 115000u));
    got = get("stats");
    CHECK(got.generation == 2u && got.data == "v1");

    // Another save, or the same one after a minute, is a load even with the
    // same blobs.
    CHECK(save_blob_state::loaded("SARC0002", {{"stats", "v1"}}, 120000u));
    CHECK(save_blob_state::loaded("SARC0002", {{"stats", "v1"}}, 200000u));
    CHECK(get("stats").generation == 4u);

    // Other bytes for a known name: a load.
    CHECK(save_blob_state::loaded("SARC0002", {{"stats", "v3"}}, 201000u));
    CHECK(get("stats").generation == 5u && get("stats").data == "v3");

    // A save without our blob: none, and the next save deletes ours.
    CHECK(save_blob_state::loaded("SARC0003", {{"stats", std::nullopt}}, 300000u));
    got = get("stats");
    CHECK(got.generation == 6u && !got.present && got.data.empty());
    write.clear();
    erase.clear();
    save_blob_state::to_write(write, erase);
    CHECK(write.empty() && erase.size() == 1u && erase[0] == "stats");
    return true;
}

// A name first asked for after a load was not read from that save: nothing
// of it is set, written or deleted until the next load.
bool test_late_name()
{
    fresh();
    CHECK(get("early").status == SaveBlobStatus::ok);
    CHECK(save_blob_state::loaded("SARC0001", {{"early", "e"}}, 100000u));
    const Got late = get("late");
    CHECK(late.status == SaveBlobStatus::ok && late.generation == 1u && !late.present && !late.known);
    CHECK(get("early").known);
    CHECK(set("late", 1u, "lost") == SaveBlobStatus::stale);
    std::map<std::string, std::string> write;
    std::vector<std::string> erase;
    save_blob_state::to_write(write, erase);
    CHECK(write.size() == 1u && write.count("early") == 1u && erase.empty());
    CHECK(save_blob_state::names().at("late") == false);

    // The same load read again with the late name in it: still the same
    // load, and the late name stays unknown until the next one.
    CHECK(!save_blob_state::loaded("SARC0001", {{"early", "e"}, {"late", "l"}}, 110000u));
    CHECK(set("late", 1u, "lost") == SaveBlobStatus::stale);

    CHECK(save_blob_state::loaded("SARC0002", {{"early", "e"}, {"late", "l"}}, 300000u));
    CHECK(get("late").present && get("late").data == "l");
    CHECK(set("late", 2u, "l2") == SaveBlobStatus::ok);
    return true;
}

// A name asked for while a load reads the save (after the names were taken)
// is not in that read: not known, so neither set nor deleted. Also before the
// first load, where a new name is known at once.
bool test_name_during_read()
{
    fresh();
    CHECK(get("first").status == SaveBlobStatus::ok);
    CHECK(get("during").status == SaveBlobStatus::ok);
    CHECK(save_blob_state::loaded("SARC0001", {{"first", "f"}}, 100000u));
    CHECK(save_blob_state::names().at("during") == false);
    CHECK(set("during", 1u, "x") == SaveBlobStatus::stale);
    std::map<std::string, std::string> write;
    std::vector<std::string> erase;
    save_blob_state::to_write(write, erase);
    CHECK(write.size() == 1u && write.count("first") == 1u && erase.empty());
    return true;
}

// A failed read is no "missing": the name is not known for that load, and
// its blob in the save is neither written nor deleted.
bool test_failed_read()
{
    fresh();
    CHECK(get("stats").status == SaveBlobStatus::ok);
    CHECK(save_blob_state::loaded("SARC0001", {{"stats", "v1"}}, 100000u));
    CHECK(set("stats", 1u, "v2") == SaveBlobStatus::ok);
    CHECK(save_blob_state::loaded("SARC0002", {}, 200000u));
    const Got got = get("stats");
    CHECK(got.generation == 2u && !got.present && !got.known);
    CHECK(set("stats", 2u, "v3") == SaveBlobStatus::stale);
    std::map<std::string, std::string> write;
    std::vector<std::string> erase;
    save_blob_state::to_write(write, erase);
    CHECK(write.empty() && erase.empty());
    return true;
}

// While the title reads a story save a set is refused: the read's outcome
// decides what it belongs to. Before the first load a name is known at once.
bool test_set_during_read()
{
    fresh();
    const Got first = get("stats");
    CHECK(first.known && first.generation == 0u);
    CHECK(save_blob_state::loaded("SARC0001", {{"stats", "v1"}}, 100000u));
    CHECK(set("stats", 1u, "v2") == SaveBlobStatus::ok);
    save_blob_state::read_begins();
    CHECK(set("stats", 1u, "v3") == SaveBlobStatus::stale);
    CHECK(save_blob_state::loaded("SARC0002", {{"stats", "w1"}}, 200000u));
    const Got got = get("stats");
    CHECK(got.generation == 2u && got.data == "w1" && got.known);
    CHECK(set("stats", 2u, "w2") == SaveBlobStatus::ok);

    // The same load read again: refused during the read, accepted after it.
    fresh();
    CHECK(get("stats").status == SaveBlobStatus::ok);
    CHECK(save_blob_state::loaded("SARC0001", {{"stats", "v1"}}, 100000u));
    save_blob_state::read_begins();
    CHECK(set("stats", 1u, "v2") == SaveBlobStatus::stale);
    CHECK(!save_blob_state::loaded("SARC0001", {{"stats", "v1"}}, 110000u));
    CHECK(set("stats", 1u, "v2") == SaveBlobStatus::ok);
    return true;
}

// The title reads the first save before scripts start: a name first asked
// for after it is read then from that load's container, once.
bool test_late_read_found()
{
    with_fake(SaveBlobLateRead::found, "s1");
    CHECK(save_blob_state::loaded("SARC0015", {}, 100000u));
    CHECK(!save_blob_state::loaded("SARC0015", {}, 110000u));
    Got got = get("stats");
    CHECK(fake.calls == 1 && fake.container == "SARC0015" && fake.name == "stats");
    CHECK(got.generation == 1u && got.known && got.present && got.data == "s1");
    got = get("stats");
    CHECK(fake.calls == 1 && got.known && got.data == "s1");
    CHECK(set("stats", 1u, "s2") == SaveBlobStatus::ok);
    std::map<std::string, std::string> write;
    std::vector<std::string> erase;
    save_blob_state::to_write(write, erase);
    CHECK(write.size() == 1u && write["stats"] == "s2" && erase.empty());

    // The last read of the same load, now with the name: still that load.
    with_fake(SaveBlobLateRead::found, "s1");
    CHECK(save_blob_state::loaded("SARC0015", {}, 100000u));
    CHECK(get("stats").data == "s1");
    CHECK(!save_blob_state::loaded("SARC0015", {{"stats", "s1"}}, 120000u));
    CHECK(get("stats").generation == 1u);
    return true;
}

bool test_late_read_absent()
{
    with_fake(SaveBlobLateRead::absent, "ignored");
    CHECK(save_blob_state::loaded("SARC0003", {}, 100000u));
    const Got got = get("stats");
    CHECK(fake.calls == 1 && got.known && !got.present && got.data.empty());
    std::map<std::string, std::string> write;
    std::vector<std::string> erase;
    save_blob_state::to_write(write, erase);
    CHECK(write.empty() && erase.size() == 1u && erase[0] == "stats");
    return true;
}

// Whether a name is known is settled when it is first asked for and holds for
// the generation: a failed late read is not tried again, and a name whose read
// failed at a load is not read late.
bool test_late_read_failed()
{
    with_fake(SaveBlobLateRead::failed);
    CHECK(save_blob_state::loaded("SARC0001", {}, 100000u));
    Got got = get("stats");
    CHECK(fake.calls == 1 && !got.known && !got.present);
    CHECK(set("stats", 1u, "x") == SaveBlobStatus::stale);
    fake.result = SaveBlobLateRead::found;
    fake.data = "late";
    got = get("stats");
    CHECK(fake.calls == 1 && !got.known);
    std::map<std::string, std::string> write;
    std::vector<std::string> erase;
    save_blob_state::to_write(write, erase);
    CHECK(write.empty() && erase.empty());

    // The next load reads it.
    CHECK(save_blob_state::loaded("SARC0002", {{"stats", "v2"}}, 200000u));
    got = get("stats");
    CHECK(got.generation == 2u && got.known && got.data == "v2");

    // A load whose read of it fails: unknown for that load, no late read.
    CHECK(save_blob_state::loaded("SARC0003", {}, 300000u));
    got = get("stats");
    CHECK(fake.calls == 1 && got.generation == 3u && !got.known);
    CHECK(set("stats", 3u, "x") == SaveBlobStatus::stale);
    return true;
}

// Nothing to read before the first load; without a reader a late name stays
// unknown.
bool test_late_read_none()
{
    with_fake(SaveBlobLateRead::found, "x");
    CHECK(get("early").known);
    CHECK(fake.calls == 0);
    fresh();
    CHECK(save_blob_state::loaded("SARC0001", {}, 100000u));
    CHECK(!get("stats").known);
    return true;
}

// A name first asked for while the title reads a story save is left to that
// read; when the read did not include it, it stays unknown for that load, even
// when the same load is read again or the name is asked for again.
bool test_late_read_during_read()
{
    with_fake(SaveBlobLateRead::found, "old");
    CHECK(save_blob_state::loaded("SARC0001", {}, 100000u));
    save_blob_state::read_begins();
    Got got = get("stats");
    CHECK(fake.calls == 0 && got.generation == 1u && !got.known);
    CHECK(!save_blob_state::loaded("SARC0001", {}, 110000u));
    got = get("stats");
    CHECK(fake.calls == 0 && got.generation == 1u && !got.known);
    CHECK(set("stats", 1u, "x") == SaveBlobStatus::stale);
    CHECK(save_blob_state::loaded("SARC0002", {{"stats", "s"}}, 300000u));
    got = get("stats");
    CHECK(fake.calls == 0 && got.known && got.data == "s");
    return true;
}

// A set before any get of the name reads it late too: the set then takes the
// loaded save's place.
bool test_late_read_set_first()
{
    with_fake(SaveBlobLateRead::found, "loaded");
    CHECK(save_blob_state::loaded("SARC0001", {}, 100000u));
    CHECK(set("stats", 1u, "mine") == SaveBlobStatus::ok);
    CHECK(fake.calls == 1);
    const Got got = get("stats");
    CHECK(got.known && got.data == "mine");
    return true;
}

bool test_not_installed()
{
    CHECK(!save_blob_installed());
#ifndef _WIN32
    CHECK(install_save_blob(0u, nullptr) != nullptr);
#endif
    return true;
}

} // namespace

int main()
{
    struct Test {
        const char* name;
        bool (*fn)();
    };
    const Test tests[] = {
        {"names", test_names},
        {"load_set_save", test_load_set_save},
        {"late_name", test_late_name},
        {"name_during_read", test_name_during_read},
        {"failed_read", test_failed_read},
        {"set_during_read", test_set_during_read},
        {"late_read_found", test_late_read_found},
        {"late_read_absent", test_late_read_absent},
        {"late_read_failed", test_late_read_failed},
        {"late_read_none", test_late_read_none},
        {"late_read_during_read", test_late_read_during_read},
        {"late_read_set_first", test_late_read_set_first},
        {"not_installed", test_not_installed},
    };
    int failed = 0;
    for (const auto& test : tests) {
        const bool ok = test.fn();
        std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", test.name);
        if (!ok)
            ++failed;
    }
    return failed == 0 ? 0 : 1;
}
