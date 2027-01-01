#include <vise/log_writer.hpp>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace {

using vise::core::LogWriter;

#define CHECK(expr)                                                           \
    do {                                                                      \
        if (!(expr)) {                                                        \
            std::fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #expr);   \
            return 1;                                                         \
        }                                                                     \
    } while (false)

std::filesystem::path temp_log(const char* name)
{
    std::error_code ec;
    auto dir = std::filesystem::temp_directory_path(ec) / "vise_log_writer_tests";
    std::filesystem::create_directories(dir, ec);
    return dir / name;
}

std::string read_all(const std::filesystem::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::size_t count_lines(const std::string& text)
{
    std::size_t n = 0;
    for (char c : text)
        n += (c == '\n') ? 1u : 0u;
    return n;
}

int writes_lines_in_order()
{
    const auto path = temp_log("order.log");
    LogWriter w;
    CHECK(w.open(path));
    CHECK(w.is_open());
    w.write_line("INFO", "first", false);
    w.write_line("WARN", "second", false);
    w.write_line("INFO", "", false);
    CHECK(w.flush());
    CHECK(read_all(path) == "[INFO] first\n[WARN] second\n[INFO] \n");
    CHECK(w.lines_queued() == 3u);
    CHECK(w.lines_written() == 3u);
    w.close();
    CHECK(!w.is_open());
    return 0;
}

int urgent_line_is_on_file_when_write_returns()
{
    const auto path = temp_log("urgent.log");
    LogWriter w;
    CHECK(w.open(path));
    w.write_line("INFO", "before", false);
    w.write_line("ERROR", "it broke", true);
    // No flush: an urgent line, and every line before it, is already written.
    CHECK(read_all(path) == "[INFO] before\n[ERROR] it broke\n");
    w.close();
    return 0;
}

int close_writes_everything_queued()
{
    const auto path = temp_log("drain.log");
    LogWriter w;
    CHECK(w.open(path));
    for (int i = 0; i < 20000; ++i)
        w.write_line("INFO", "line " + std::to_string(i), false);
    w.close();
    const std::string text = read_all(path);
    CHECK(count_lines(text) == 20000u);
    CHECK(text.rfind("[INFO] line 19999\n") == text.size() - 18u);
    return 0;
}

int drops_lines_after_close_and_reopen_truncates()
{
    const auto path = temp_log("reopen.log");
    LogWriter w;
    CHECK(w.open(path));
    w.write_line("INFO", "old", false);
    w.close();
    w.write_line("INFO", "after close", false);
    CHECK(read_all(path) == "[INFO] old\n");
    CHECK(w.open(path));
    w.write_line("INFO", "new", false);
    CHECK(w.flush());
    CHECK(read_all(path) == "[INFO] new\n");
    w.close();
    w.close(); // a second close is harmless
    return 0;
}

int threads_never_mix_lines()
{
    const auto path = temp_log("threads.log");
    LogWriter w;
    CHECK(w.open(path));
    constexpr int threads = 4;
    constexpr int each = 3000;
    std::vector<std::thread> pool;
    for (int t = 0; t < threads; ++t) {
        pool.emplace_back([&w, t] {
            const std::string body = "thread " + std::to_string(t) + " says hello there";
            for (int i = 0; i < each; ++i)
                w.write_line("INFO", body, (i % 500) == 0);
        });
    }
    for (auto& th : pool)
        th.join();
    w.close();
    const std::string text = read_all(path);
    CHECK(count_lines(text) == static_cast<std::size_t>(threads * each));
    std::size_t start = 0;
    while (start < text.size()) {
        const std::size_t end = text.find('\n', start);
        CHECK(end != std::string::npos);
        const std::string line = text.substr(start, end - start);
        CHECK(line.size() == 32u && line.rfind("[INFO] thread ", 0) == 0 &&
              line.find(" says hello there") == 15u);
        start = end + 1;
    }
    return 0;
}

int storm_past_the_buffer_cap_still_lands()
{
    const auto path = temp_log("storm.log");
    LogWriter w;
    CHECK(w.open(path));
    const std::string big(64 * 1024, 'x');
    const int lines = static_cast<int>((LogWriter::max_pending_bytes * 3) / big.size());
    for (int i = 0; i < lines; ++i)
        w.write_line("INFO", big, false);
    w.close();
    const std::string text = read_all(path);
    CHECK(count_lines(text) == static_cast<std::size_t>(lines));
    CHECK(text.size() == static_cast<std::size_t>(lines) * (big.size() + 8u));
    return 0;
}

int refuses_an_unopenable_path()
{
    LogWriter w;
    CHECK(!w.open(temp_log("no_such_dir") / "sub" / "x.log"));
    CHECK(!w.is_open());
    w.write_line("INFO", "dropped", true); // returns at once, no writer to wait on
    CHECK(w.lines_queued() == 0u);
    return 0;
}

int fallback_opens_first_writable_candidate()
{
    std::error_code ec;
    const auto blocked_dir = temp_log("blocked_primary_dir");
    std::filesystem::create_directories(blocked_dir, ec);
    const auto fallback_root = temp_log("fallback_root");
    std::filesystem::remove_all(fallback_root, ec);
    const auto fallback_log = fallback_root / "VISE" / "vise.log";

    LogWriter w;
    std::filesystem::path opened;
    CHECK(w.open_with_fallbacks({blocked_dir, fallback_log}, &opened));
    CHECK(w.is_open());
    CHECK(opened == fallback_log);
    w.write_line("WARN", "logged via fallback", true);
    w.close();
    CHECK(read_all(fallback_log) == "[WARN] logged via fallback\n");
    return 0;
}

int fallback_fails_cleanly_when_all_unopenable()
{
    std::error_code ec;
    const auto dir_a = temp_log("blocked_all_a");
    const auto dir_b = temp_log("blocked_all_b");
    std::filesystem::create_directories(dir_a, ec);
    std::filesystem::create_directories(dir_b, ec);

    LogWriter w;
    std::filesystem::path opened = temp_log("stale.log");
    CHECK(!w.open_with_fallbacks({dir_a, dir_b}, &opened));
    CHECK(!w.is_open());
    CHECK(opened.empty());
    w.write_line("ERROR", "in-memory only", true);
    CHECK(w.lines_queued() == 0u);
    return 0;
}

#if defined(_WIN32)
int fallback_handles_readonly_primary_file_without_blocking()
{
    std::error_code ec;
    const auto primary = temp_log("readonly_primary.log");
    const auto fallback = temp_log("readonly_fallback.log");
    SetFileAttributesW(primary.c_str(), FILE_ATTRIBUTE_NORMAL);
    std::filesystem::remove(primary, ec);
    std::filesystem::remove(fallback, ec);
    {
        std::ofstream seed(primary, std::ios::binary | std::ios::trunc);
        seed << "locked";
    }
    CHECK(SetFileAttributesW(primary.c_str(), FILE_ATTRIBUTE_READONLY) != 0);

    LogWriter w;
    std::filesystem::path opened;
    CHECK(w.open_with_fallbacks({primary, fallback}, &opened));
    CHECK(w.is_open());
    CHECK(opened == fallback);
    w.write_line("INFO", "sandbox fallback ok", true);
    w.close();
    CHECK(read_all(fallback) == "[INFO] sandbox fallback ok\n");

    // When only the read-only path is given, open_with_fallbacks fails cleanly and never blocks.
    LogWriter blocked_only;
    CHECK(!blocked_only.open_with_fallbacks({primary}, &opened));
    CHECK(!blocked_only.is_open());
    CHECK(opened.empty());
    blocked_only.write_line("ERROR", "never blocks", true);
    CHECK(blocked_only.lines_queued() == 0u);

    SetFileAttributesW(primary.c_str(), FILE_ATTRIBUTE_NORMAL);
    std::filesystem::remove(primary, ec);
    std::filesystem::remove(fallback, ec);
    return 0;
}
#endif

#if defined(_WIN32)
int crash_flush_writes_queued_lines_and_the_crash_line()
{
    const auto path = temp_log("crash_flush.log");
    LogWriter w;
    CHECK(w.open(path));
    const std::string big(2048, 'q');
    for (int i = 0; i < 300; ++i)
        w.write_line("INFO", big, false);
    // No flush() and no waiting on the writer thread: this is the crash path.
    w.flush_queued_now("vise_core: unhandled exception 0xC0000005 at 0x1");
    const std::string text = read_all(path);
    CHECK(count_lines(text) == 301u);
    CHECK(text.find("[ERROR] vise_core: unhandled exception 0xC0000005 at 0x1\n") != std::string::npos);
    CHECK(text.find("[ERROR] vise_core: unhandled exception 0xC0000005 at 0x1\n") ==
          text.rfind("[ERROR] vise_core: unhandled exception 0xC0000005 at 0x1\n"));
    // A second crash flush has nothing queued left and adds no crash line.
    w.flush_queued_now();
    CHECK(count_lines(read_all(path)) == 301u);
    w.close();
    return 0;
}
#endif

int crash_flush_without_open_file_is_harmless()
{
    LogWriter w;
    w.flush_queued_now("vise_core: unhandled exception 0xC0000005 at 0x1");
    CHECK(!w.is_open());
    return 0;
}

#if defined(_WIN32)
bool raise_fatal_exception_and_catch(DWORD code) noexcept
{
    __try {
        RaiseException(code, 0, 0, nullptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
    return false;
}

int crash_handler_flushes_before_the_exception_continues()
{
    const auto path = temp_log("crash_handler.log");
    LogWriter w;
    CHECK(w.open(path));
    LogWriter::install_crash_flush();
    LogWriter::set_crash_stage("plugin-load");
    CHECK(std::string(LogWriter::crash_stage()) == "plugin-load");
    for (int i = 0; i < 200; ++i)
        w.write_line("INFO", "queued line", false);
    CHECK(raise_fatal_exception_and_catch(EXCEPTION_ACCESS_VIOLATION));
    const std::string text = read_all(path);
    CHECK(count_lines(text) == 202u);
    CHECK(text.find("[STAGE] plugin-load\n") != std::string::npos);
    CHECK(text.find("[ERROR] vise_core: unhandled exception 0xC0000005 at ") != std::string::npos);
    CHECK(text.find("[stage: plugin-load]") != std::string::npos);
    LogWriter::set_crash_stage(nullptr);
    w.close();
    return 0;
}

int crash_handler_reports_a_repeated_fault_once()
{
    const auto path = temp_log("repeated_fault.log");
    LogWriter w;
    LogWriter::install_crash_flush();
    // Without a file it cannot be reported yet, so the next one has to be.
    CHECK(raise_fatal_exception_and_catch(EXCEPTION_ILLEGAL_INSTRUCTION));
    CHECK(w.open(path));
    for (int i = 0; i < 1000; ++i)
        CHECK(raise_fatal_exception_and_catch(EXCEPTION_ILLEGAL_INSTRUCTION));
    CHECK(count_lines(read_all(path)) == 1u);
    // Another fault at the same address is still reported.
    for (int i = 0; i < 1000; ++i)
        CHECK(raise_fatal_exception_and_catch(EXCEPTION_PRIV_INSTRUCTION));
    // The log goes on behind both lines.
    w.write_line("INFO", "after", false);
    w.close();
    const std::string text = read_all(path);
    CHECK(count_lines(text) == 3u);
    CHECK(text.find("[ERROR] vise_core: unhandled exception 0xC000001D at ") == 0u);
    CHECK(text.find("\n[ERROR] vise_core: unhandled exception 0xC0000096 at ") != std::string::npos);
    CHECK(text.ends_with("\n[INFO] after\n"));
    return 0;
}
#endif

} // namespace

int main()
{
    int failures = 0;
    failures += writes_lines_in_order();
    failures += urgent_line_is_on_file_when_write_returns();
    failures += close_writes_everything_queued();
    failures += drops_lines_after_close_and_reopen_truncates();
    failures += threads_never_mix_lines();
    failures += storm_past_the_buffer_cap_still_lands();
    failures += refuses_an_unopenable_path();
    failures += fallback_opens_first_writable_candidate();
    failures += fallback_fails_cleanly_when_all_unopenable();
#if defined(_WIN32)
    failures += fallback_handles_readonly_primary_file_without_blocking();
#endif
#if defined(_WIN32)
    failures += crash_flush_writes_queued_lines_and_the_crash_line();
#endif
    failures += crash_flush_without_open_file_is_harmless();
#if defined(_WIN32)
    failures += crash_handler_flushes_before_the_exception_continues();
    failures += crash_handler_reports_a_repeated_fault_once();
#endif
    if (failures != 0) {
        std::fprintf(stderr, "log_writer_tests: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("log_writer_tests: all passed\n");
    return 0;
}
