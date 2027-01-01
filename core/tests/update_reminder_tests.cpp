#include <vise/core_config.hpp>
#include <vise/update_reminder.hpp>

#include <cstdio>
#include <string>
#include <string_view>

namespace {

using vise::core::ReleaseVersion;
using vise::core::UpdateReminderState;
using vise::core::UpdateWatermark;
using vise::core::compare_release_versions;
using vise::core::evaluate_update_watermark;
using vise::core::extract_release_tag_name;
using vise::core::format_update_line;
using vise::core::is_newer_release;
using vise::core::kEmbeddedReleaseVersion;
using vise::core::kOutdatedWatermarkTitle;
using vise::core::kUpdateLinePrefix;
using vise::core::parse_core_config;
using vise::core::parse_release_version;
using vise::core::read_update_reminder_enabled;
using vise::core::rewrite_update_reminder_ini;

#define CHECK(expr)                                                         \
    do {                                                                    \
        if (!(expr)) {                                                      \
            std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #expr); \
            return 1;                                                       \
        }                                                                   \
    } while (false)

int test_semver_parse_and_v_prefix()
{
    ReleaseVersion version{};
    CHECK(parse_release_version("0.9.5", version));
    CHECK(version.major == 0u && version.minor == 9u && version.patch == 5u);
    CHECK(!version.prerelease);
    CHECK(version.display == "0.9.5");

    CHECK(parse_release_version("v0.9.5", version));
    CHECK(version.display == "0.9.5");
    CHECK(parse_release_version("V0.9.5", version));
    CHECK(version.display == "0.9.5");
    CHECK(parse_release_version("  v1.2.3  ", version));
    CHECK(version.major == 1u && version.minor == 2u && version.patch == 3u);

    CHECK(parse_release_version("v1.2.3+build.5", version));
    CHECK(!version.prerelease);
    CHECK(version.display == "1.2.3");

    CHECK(parse_release_version("v1.2.3-rc.1", version));
    CHECK(version.prerelease);
    CHECK(version.pre_ids.size() == 2u);
    CHECK(version.pre_ids[0] == "rc");
    CHECK(version.pre_ids[1] == "1");
    CHECK(version.display == "1.2.3-rc.1");

    CHECK(parse_release_version("v1.2.3-rc.1+meta", version));
    CHECK(version.display == "1.2.3-rc.1");

    CHECK(parse_release_version(kEmbeddedReleaseVersion, version));
    CHECK(!version.display.empty());

    for (std::string_view bad : {"", "v", "1", "1.2", "v1.2.", "01", "1.2.3-",
                                 "1.2.3+", "1.2.3-.", "1.2.3-rc..1", "1.2.3-rc.",
                                 "nope", "1.2.3.4", "1.2.3-rc_1"}) {
        ReleaseVersion rejected{};
        CHECK(!parse_release_version(bad, rejected));
    }
    return 0;
}

int test_semver_order_and_prerelease()
{
    auto order = [](std::string_view a, std::string_view b) -> int {
        ReleaseVersion left{};
        ReleaseVersion right{};
        if (!parse_release_version(a, left) || !parse_release_version(b, right))
            return 99;
        return compare_release_versions(left, right);
    };

    CHECK(order("1.0.0-alpha", "1.0.0-alpha.1") < 0);
    CHECK(order("1.0.0-alpha.1", "1.0.0-alpha.beta") < 0);
    CHECK(order("1.0.0-alpha.beta", "1.0.0-beta") < 0);
    CHECK(order("1.0.0-beta", "1.0.0-beta.2") < 0);
    CHECK(order("1.0.0-beta.2", "1.0.0-beta.11") < 0);
    CHECK(order("1.0.0-beta.11", "1.0.0-rc.1") < 0);
    CHECK(order("1.0.0-rc.1", "1.0.0") < 0);
    CHECK(order("v1.0.0", "1.0.0") == 0);
    CHECK(order("1.0.0+aaa", "v1.0.0+zzz") == 0);
    CHECK(order("0.9.5", "v0.9.6") < 0);
    CHECK(order("0.9.6", "v0.9.5") > 0);
    CHECK(order("1.0.0", "v1.0.1-alpha") < 0);
    CHECK(order("v0.10.0", "v0.9.10") > 0);
    CHECK(order("v0.9.10", "v0.9.9") > 0);

    CHECK(!is_newer_release("0.9.5", "v0.9.5"));
    CHECK(!is_newer_release("v0.9.5", "0.9.5"));
    CHECK(!is_newer_release("v0.9.5", "V0.9.4"));
    CHECK(!is_newer_release("1.0.0", "v1.0.0-rc.1"));
    CHECK(!is_newer_release("1.0.0", "v1.0.0+build"));
    CHECK(!is_newer_release("0.9.5", "not-a-version"));
    CHECK(!is_newer_release("", "1.0.0"));
    CHECK(!is_newer_release("1.2", "1.2.1"));
    CHECK(is_newer_release("0.9.5", "v0.9.6"));
    CHECK(is_newer_release("v0.9.5", "0.9.6"));
    CHECK(is_newer_release("1.0.0-rc.1", "v1.0.0"));
    CHECK(is_newer_release("1.0.0", "v1.0.1-alpha"));
    CHECK(is_newer_release("0.9.5", "v0.10.0"));
    return 0;
}

int test_tag_name_json()
{
    std::string tag;
    CHECK(extract_release_tag_name(
        R"({"url":"https://api.github.com","tag_name":"v1.2.3","name":"1.2.3"})", tag));
    CHECK(tag == "v1.2.3");

    CHECK(extract_release_tag_name("{\n  \"tag_name\" : \"v0.9.6\"\n}", tag));
    CHECK(tag == "v0.9.6");

    CHECK(extract_release_tag_name(R"({"draft_tag_name":"v9.9.9","tag_name":"v1.0.0"})", tag));
    CHECK(tag == "v1.0.0");

    CHECK(extract_release_tag_name(R"({"tag_name":"v1.0.0-rc.1","assets":[{"tag_name":"nope"}]})",
                                   tag));
    CHECK(tag == "v1.0.0-rc.1");

    CHECK(!extract_release_tag_name(R"({"tag_name":null})", tag));
    CHECK(!extract_release_tag_name(R"({"tag_name":""})", tag));
    CHECK(!extract_release_tag_name(R"({"name":"v1.2.3"})", tag));
    CHECK(!extract_release_tag_name("", tag));
    CHECK(!extract_release_tag_name(R"({"tag_name": "v1.0.0})", tag));

    const char* body =
        R"({"tag_name":"v2.0.0","body":"ship it","assets":[{"name":"vise.zip"}]})";
    CHECK(extract_release_tag_name(body, tag));
    CHECK(is_newer_release("0.9.5", tag));
    const UpdateWatermark mark = evaluate_update_watermark(true, "0.9.5", tag);
    CHECK(mark.visible);
    CHECK(mark.title == kOutdatedWatermarkTitle);
    CHECK(mark.update_line == "Update to: 2.0.0");
    return 0;
}

int test_watermark_visibility()
{
    const UpdateWatermark hidden_off = evaluate_update_watermark(false, "0.9.5", "v9.9.9");
    CHECK(!hidden_off.visible);
    CHECK(hidden_off.title.empty());
    CHECK(hidden_off.update_line.empty());

    const UpdateWatermark same = evaluate_update_watermark(true, "v0.9.5", "0.9.5");
    CHECK(!same.visible);

    const UpdateWatermark older = evaluate_update_watermark(true, "0.9.5", "v0.9.4");
    CHECK(!older.visible);

    const UpdateWatermark pre = evaluate_update_watermark(true, "1.0.0", "v1.0.0-rc.1");
    CHECK(!pre.visible);

    const UpdateWatermark newer = evaluate_update_watermark(true, "0.9.5", "v0.9.6");
    CHECK(newer.visible);
    CHECK(newer.title == "Outdated VISE");
    CHECK(newer.title == kOutdatedWatermarkTitle);
    CHECK(newer.update_line == "Update to: 0.9.6");
    CHECK(newer.update_line == format_update_line("0.9.6"));
    CHECK(kUpdateLinePrefix == "Update to: ");

    const UpdateWatermark pre_newer = evaluate_update_watermark(true, "0.9.5", "v0.9.6-rc.1");
    CHECK(pre_newer.visible);
    CHECK(pre_newer.update_line == "Update to: 0.9.6-rc.1");

    const UpdateWatermark junk = evaluate_update_watermark(true, "0.9.5", "latest");
    CHECK(!junk.visible);
    return 0;
}

int test_atomic_state()
{
    UpdateReminderState state;
    CHECK(state.enabled());
    CHECK(!state.checked());
    CHECK(!state.outdated());
    CHECK(!state.watermark_visible());
    CHECK(state.watermark_title().empty());
    CHECK(state.watermark_update_line().empty());
    CHECK(state.latest_version().empty());

    state.apply_fetched_release("0.9.5", "v0.9.5");
    CHECK(state.checked());
    CHECK(!state.outdated());
    CHECK(state.latest_version() == "0.9.5");
    CHECK(!state.watermark_visible());

    state.apply_fetched_release("0.9.5", "v0.9.4");
    CHECK(state.checked());
    CHECK(!state.outdated());
    CHECK(state.latest_version() == "0.9.4");
    CHECK(!state.watermark_visible());

    state.apply_fetched_release("v0.9.5", "v0.9.6");
    CHECK(state.checked());
    CHECK(state.outdated());
    CHECK(state.latest_version() == "0.9.6");
    CHECK(state.watermark_visible());
    CHECK(state.watermark_title() == "Outdated VISE");
    CHECK(state.watermark_update_line() == "Update to: 0.9.6");

    state.set_enabled(false);
    CHECK(!state.enabled());
    CHECK(state.outdated());
    CHECK(!state.watermark_visible());
    CHECK(state.watermark_title().empty());
    CHECK(state.watermark_update_line().empty());

    state.set_enabled(true);
    CHECK(state.watermark_visible());
    CHECK(state.watermark_update_line() == "Update to: 0.9.6");

    state.apply_fetched_release("0.9.5", "not a tag");
    CHECK(state.checked());
    CHECK(!state.outdated());
    CHECK(state.latest_version().empty());
    CHECK(!state.watermark_visible());

    state.note_check_failed();
    CHECK(state.checked());
    CHECK(!state.outdated());
    CHECK(!state.watermark_visible());

    state.reset();
    CHECK(state.enabled());
    CHECK(!state.checked());
    CHECK(!state.outdated());

    UpdateReminderState& shared = vise::core::update_reminder_state();
    shared.reset();
    shared.set_enabled(false);
    shared.apply_fetched_release("0.9.5", "v1.0.0");
    CHECK(shared.outdated());
    CHECK(!shared.watermark_visible());
    shared.set_enabled(true);
    CHECK(shared.watermark_title() == "Outdated VISE");
    CHECK(shared.watermark_update_line() == "Update to: 1.0.0");
    shared.reset();
    return 0;
}

int test_external_note_goes_away()
{
    constexpr auto shown = vise::core::kExternalWatermarkMs;
    UpdateReminderState state;
    CHECK(!state.watermark_visible_external(500u));
    state.apply_fetched_release("1.2.2", "v1.2.5");
    // The time runs from the first frame with the note, not from the start.
    CHECK(state.watermark_visible_external(1'000u));
    CHECK(state.watermark_visible_external(1'000u + shown - 1u));
    CHECK(!state.watermark_visible_external(1'000u + shown));
    CHECK(!state.watermark_visible_external(9'000u + shown));
    // The DX12 overlay draws in the game's own frame and keeps it.
    CHECK(state.watermark_visible());

    // Off and on again shows it once more.
    state.set_enabled(false);
    CHECK(!state.watermark_visible_external(10'000u + shown));
    state.set_enabled(true);
    CHECK(state.watermark_visible_external(20'000u + shown));
    return 0;
}

int test_ini_and_core_config()
{
    const auto defaults = parse_core_config("");
    CHECK(defaults.ok);
    CHECK(defaults.config.update_reminder);
    CHECK(read_update_reminder_enabled(""));

    const auto off = parse_core_config("[vise]\nupdate_reminder = false\n");
    CHECK(off.ok);
    CHECK(!off.config.update_reminder);
    CHECK(!read_update_reminder_enabled("[vise]\nupdate_reminder = false\n"));

    const auto alias = parse_core_config("check_updates = 0\n");
    CHECK(alias.ok);
    CHECK(!alias.config.update_reminder);
    CHECK(!read_update_reminder_enabled("check_updates = 0\n"));

    const auto on = parse_core_config("update_reminder = false\ncheck_updates = true\n");
    CHECK(on.ok);
    CHECK(on.config.update_reminder);
    CHECK(read_update_reminder_enabled("update_reminder = false\ncheck_updates = true\n"));

    const auto last_off = parse_core_config("Check_Updates = true\nUpdate_Reminder = 0\n");
    CHECK(last_off.ok);
    CHECK(!last_off.config.update_reminder);

    const auto bad = parse_core_config("update_reminder = maybe\n");
    CHECK(!bad.ok);
    CHECK(bad.config.update_reminder);
    CHECK(bad.error.find("update_reminder") != std::string::npos);

    const auto luau = parse_core_config("[luau]\nupdate_reminder = false\ncheck_updates = 0\n");
    CHECK(luau.ok);
    CHECK(luau.config.update_reminder);

    const std::string rewritten = rewrite_update_reminder_ini(
        "tick_hz = 60\nenable_overlay = true\n", false);
    const auto parsed_rewrite = parse_core_config(rewritten);
    CHECK(parsed_rewrite.ok);
    CHECK(!parsed_rewrite.config.update_reminder);
    CHECK(parsed_rewrite.config.tick_hz == 60u);
    CHECK(parsed_rewrite.config.enable_overlay);
    CHECK(!read_update_reminder_enabled(rewritten));

    const std::string replaced = rewrite_update_reminder_ini(
        "[vise]\r\nupdate_reminder = true\r\ncheck_updates = true\r\ntick_hz = 30\r\n"
        "[luau]\r\nmax_scripts = 32\r\n",
        false);
    CHECK(replaced.find("\r\n") != std::string::npos);
    const auto parsed_replaced = parse_core_config(replaced);
    CHECK(parsed_replaced.ok);
    CHECK(!parsed_replaced.config.update_reminder);
    CHECK(parsed_replaced.config.tick_hz == 30u);

    const std::string luau_only = rewrite_update_reminder_ini("[luau]\nmax_scripts = 8\n", false);
    const auto parsed_luau = parse_core_config(luau_only);
    CHECK(parsed_luau.ok);
    CHECK(!parsed_luau.config.update_reminder);
    CHECK(luau_only.find("[luau]") != std::string::npos);

    const std::string created = rewrite_update_reminder_ini("", true);
    CHECK(read_update_reminder_enabled(created));
    CHECK(parse_core_config(created).config.update_reminder);

    const std::string bom = rewrite_update_reminder_ini(
        "\xEF\xBB\xBF[vise]\nupdate_reminder = false\n", true);
    CHECK(static_cast<unsigned char>(bom[0]) == 0xEFu);
    CHECK(parse_core_config(bom).ok);
    CHECK(parse_core_config(bom).config.update_reminder);
    return 0;
}

} // namespace

int main()
{
    if (test_semver_parse_and_v_prefix() != 0)
        return 1;
    if (test_semver_order_and_prerelease() != 0)
        return 1;
    if (test_tag_name_json() != 0)
        return 1;
    if (test_watermark_visibility() != 0)
        return 1;
    if (test_atomic_state() != 0)
        return 1;
    if (test_external_note_goes_away() != 0)
        return 1;
    if (test_ini_and_core_config() != 0)
        return 1;
    return 0;
}
