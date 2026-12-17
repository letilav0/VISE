#include <vise/log_writer.hpp>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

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
    if (failures != 0) {
        std::fprintf(stderr, "log_writer_tests: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("log_writer_tests: all passed\n");
    return 0;
}
