#include "shellstead/overlay_text.hpp"
#include "shellstead/protocol.hpp"
#include "test_support.hpp"
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string_view>
#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace {
using shellstead::overlay_text_limit;
using shellstead::test::require;
using shellstead::test::TemporaryDirectory;
const std::string replacement = "\xef\xbf\xbd";
template<class Operation> void rejects(Operation operation, const std::string& diagnostic) {
    try { operation(); }
    catch (const std::runtime_error& error) {
        require(std::string(error.what()).find(diagnostic) != std::string::npos,
            "expected diagnostic '" + diagnostic + "', got: " + error.what());
        return;
    }
    throw std::runtime_error("expected rejection: " + diagnostic);
}
void write(const std::filesystem::path& path, const std::string& bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc); output << bytes;
    require(bool(output), "write overlay fixture");
}
std::string read(const std::filesystem::path& path, std::optional<int> tail = std::nullopt) {
    auto content = shellstead::read_overlay_text(path, tail);
    require(content.size() <= overlay_text_limit, "normalized text budget");
    auto wire = shellstead::Json({{"content", content}}).dump();
    require(shellstead::Json::parse(wire).at("content") == content, "strict JSON serialization round-trip");
    return content;
}
void utf8_tests(const std::filesystem::path& path) {
    const std::string valid = "ASCII \xc2\xa2 \xe2\x82\xac \xf0\x9f\x98\x80\n";
    write(path, valid); require(read(path) == valid, "valid UTF-8 preserved");
    write(path, std::string("a\0b\n", 4)); require(read(path) == std::string("a\0b\n", 4), "NUL is valid content");
    for (const std::string codepoint : {"\xc2\xa2", "\xe2\x82\xac", "\xf0\x9f\x98\x80"}) {
        for (std::size_t cut = 1; cut < codepoint.size(); ++cut) {
            const auto padding = std::string(overlay_text_limit - codepoint.size() + cut, 'z');
            write(path, codepoint + padding);
            require(read(path) == padding, "partial leading UTF-8 code point omitted at every boundary");
            write(path, std::string(99, 'p') + codepoint + padding);
            require(read(path) == padding, "boundary recognition with a seek offset");
        }
        auto suffix = std::string(overlay_text_limit - codepoint.size(), 'z');
        write(path, "prefix" + codepoint + suffix);
        require(read(path) == codepoint + suffix, "complete leading code point retained");
    }
    std::string original;
    for (std::size_t i = 0; i < 349526; ++i) original += "\xe2\x82\xac";
    require(original.size() == 1048578, "original B6 fixture byte count");
    write(path, original); require(read(path) == original.substr(3), "original B6 reproduction remains serializable");
    const std::string malformed = std::string("a") + "\xff\xc0\x80\xed\xa0\x80\xf4\x90\x80\x80" + "z";
    write(path, malformed);
    std::string expected = "a";
    for (int i = 0; i < 10; ++i) expected += replacement;
    expected += 'z'; require(read(path) == expected, "each malformed byte replaced deterministically");
    write(path, "valid\xf0\x9f\x92");
    require(read(path) == "valid" + replacement + replacement + replacement, "incomplete trailing sequence replaced");
    write(path, "valid\xf0\x9f\x92\xa9");
    require(read(path) == "valid\xf0\x9f\x92\xa9", "later complete trailing sequence recovers");
    write(path, std::string(overlay_text_limit + 9, static_cast<char>(0xff)));
    auto expanded = read(path);
    require(expanded.size() == overlay_text_limit - overlay_text_limit % 3, "replacement expansion stays within byte budget");
    for (std::size_t i = 0; i < expanded.size(); i += 3)
        require(std::string_view(expanded).substr(i, 3) == replacement, "expanded cap retains whole replacement characters");
}
void tail_tests(const std::filesystem::path& path) {
    for (const std::string suffix : {"", "\n"}) {
        write(path, "first\nsecond\nthird" + suffix);
        require(read(path, 1) == "third" + suffix, "last line");
        require(read(path, 2) == "second\nthird" + suffix, "last two lines");
        require(read(path, 3) == "first\nsecond\nthird" + suffix, "all lines");
        require(read(path, 1000000) == "first\nsecond\nthird" + suffix, "tail beyond available lines");
    }
    write(path, "\nlast\n"); require(read(path, 1) == "last\n", "newline at byte zero is a real delimiter");
    require(read(path, 2) == "\nlast\n", "leading empty line preserved when requested");
    write(path, "\n\n"); require(read(path, 1) == "\n", "blank line tail");
    write(path, "one\r\ntwo\r\n"); require(read(path, 1) == "two\r\n", "CRLF preserved");
    write(path, "bad\xff\ngood\n"); require(read(path, 1) == "good\n", "tail applies after normalization");
    write(path, ""); require(read(path, 1).empty(), "empty file");
    rejects([&] { read(path, 0); }, "between 1 and 1000000");
    rejects([&] { read(path, -1); }, "between 1 and 1000000");
    rejects([&] { read(path, 1000001); }, "between 1 and 1000000");
}
void file_tests(const std::filesystem::path& directory, const std::filesystem::path& path) {
    write(path, std::string(overlay_text_limit * 3, 'a') + "latest");
    require(read(path) == std::string(overlay_text_limit - 6, 'a') + "latest", "large file reads the bounded newest suffix");
    write(path, "shrunk\n"); require(read(path) == "shrunk\n", "shrink recovers on next read");
    {
        std::ofstream append(path, std::ios::app | std::ios::binary); append << "grown\n";
    }
    require(read(path, 1) == "grown\n", "growth recovers on next read");
    const auto rotated = directory / "rotated.log";
    std::filesystem::rename(path, rotated); write(path, "replacement\n");
    require(read(path) == "replacement\n", "rotation opens new file");
    std::filesystem::remove(path);
    rejects([&] { read(path); }, "cannot be opened");
    write(path, "returned\n"); require(read(path) == "returned\n", "missing file recovers when recreated");
    rejects([&] { read(directory); }, "overlay");
#ifndef _WIN32
    const auto fifo = directory / "stream";
    require(::mkfifo(fifo.c_str(), 0600) == 0, "create FIFO fixture");
    rejects([&] { read(fifo); }, "must be a regular file");
    const auto link = directory / "latest.log";
    std::filesystem::create_symlink(path, link);
    require(shellstead::read_overlay_text(link, std::nullopt, true) == "returned\n", "initial symlink follow should succeed");
    rejects([&] { std::ignore = shellstead::read_overlay_text(link, std::nullopt, false); }, "cannot be opened");
    const auto real_dir = directory / "real_dir";
    std::filesystem::create_directory(real_dir);
    write(real_dir / "inner.log", "nested\n");
    const auto dir_link = directory / "dir_link";
    std::filesystem::create_symlink(real_dir, dir_link);
    require(shellstead::read_overlay_text(dir_link / "inner.log", std::nullopt, true) == "nested\n", "initial parent symlink follow should succeed");
    rejects([&] { std::ignore = shellstead::read_overlay_text(dir_link / "inner.log", std::nullopt, false); }, "cannot be opened");
#endif
    const auto nul_path = shellstead::fs_path(shellstead::fs_string(path) + std::string("\0ignored", 8));
    rejects([&] { std::ignore = shellstead::read_overlay_text(nul_path); }, "NUL bytes");
}
}
int main() {
    try {
        TemporaryDirectory temporary;
        const auto path = temporary.path / "overlay.log";
        utf8_tests(path); tail_tests(path); file_tests(temporary.path, path);
        std::cout << "overlay text: UTF-8 boundaries, malformed bytes, tails, budgets and file recovery passed\n";
    } catch (const std::exception& error) {
        std::cerr << "overlay text test: " << error.what() << '\n'; return EXIT_FAILURE;
    }
}
