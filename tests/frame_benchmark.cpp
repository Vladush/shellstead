// Manual component benchmark: inject deterministic bytes through the real VT
// callback and time capture/JSON stages separately. No PTY, IPC or GUI timings.
#include "shellstead/pty_session.hpp"
#include <algorithm>
#include <chrono>
#include <iostream>

namespace {
using namespace shellstead;
using Clock = std::chrono::steady_clock;
struct SyntheticProcess final : IPtyProcess {
    Output output;
    void spawn(const SpawnOptions&, Output callback, Exit) override { output = std::move(callback); }
    [[nodiscard]] PtyWriteResult write(std::string_view data) override {
        return {PtyWriteStatus::Ok, data.size()};
    }
    void resize(std::uint16_t, std::uint16_t) override {}
    void cancel_io() noexcept override {}
    void stop() noexcept override {}
};
double milliseconds(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}
Json distribution(std::vector<double> values) {
    std::ranges::sort(values);
    return {{"median_ms", (values[49] + values[50]) / 2}, {"p95_ms", values[94]}, {"max_ms", values.back()}};
}
Json scenario(std::uint16_t cols, std::uint16_t rows, PtySession::FrameFormat format,
              const std::string& format_name, const std::string& mode) {
    auto process = std::make_unique<SyntheticProcess>(); auto* source = process.get();
    PtySession terminal(std::move(process));
    SpawnOptions options; options.cols = cols; options.rows = rows;
    terminal.spawn(options);
    for (unsigned row = 0; row < rows; ++row) source->output(std::string(cols, 'x') + "\r\n");
    auto revision = terminal.frame(0, format).at("revision").get<std::uint64_t>();
    std::vector<double> feed, capture, encode, decode;
    std::size_t bytes = 0, lines = 0;
    for (int iteration = 0; iteration < 105; ++iteration) {
        std::string output;
        if (mode == "one-row") output = "\x1b[1;1H" + std::string(cols, iteration % 2 ? 'a' : 'b');
        if (mode == "scrolling") for (int row = 0; row < 4; ++row)
            output += std::string(cols, iteration % 2 ? 'c' : 'd') + "\r\n";
        auto began = Clock::now();
        if (!output.empty()) source->output(output);
        const auto fed = milliseconds(began);
        began = Clock::now(); auto frame = terminal.frame(mode == "full-cached" ? 0 : revision, format);
        const auto captured = milliseconds(began);
        revision = frame.at("revision").get<std::uint64_t>();
        began = Clock::now(); auto wire = frame.dump(); const auto encoded = milliseconds(began);
        began = Clock::now(); auto parsed = Json::parse(wire); const auto decoded = milliseconds(began);
        if (parsed.at("revision") != revision) throw std::runtime_error("frame round trip failed");
        if (iteration >= 5) {
            feed.push_back(fed); capture.push_back(captured); encode.push_back(encoded); decode.push_back(decoded);
            bytes += wire.size(); lines += frame.at("lines").size();
        }
    }
    return {{"format", format_name}, {"mode", mode}, {"cols", cols}, {"rows", rows}, {"samples", 100},
        {"mean_bytes", static_cast<double>(bytes) / 100.0}, {"mean_changed_rows", static_cast<double>(lines) / 100.0},
        {"feed", distribution(feed)}, {"capture", distribution(capture)},
        {"encode", distribution(encode)}, {"decode", distribution(decode)}};
}
}
int main() {
    try {
        Json results = Json::array();
        for (const auto& [format, format_name] : {
                 std::pair{PtySession::FrameFormat::Cells, std::string("cells")},
                 std::pair{PtySession::FrameFormat::Runs, std::string("runs")}})
            for (const auto& size : {std::pair<std::uint16_t, std::uint16_t>{80, 24}, std::pair<std::uint16_t, std::uint16_t>{160, 48}})
                for (const auto* mode : {"idle", "one-row", "scrolling", "full-cached"})
                    results.push_back(scenario(size.first, size.second, format, format_name, mode));
        std::cout << Json({{"method", "Synthetic output through real PtySession/Ghostty callback; five warmups, 100 samples. Sequential stage timings; no OS PTY, IPC, queue wait, GUI or GPU. Decode uses nlohmann JSON, not Qt or Python."},
            {"scenarios", results}}).dump(2) << '\n';
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
