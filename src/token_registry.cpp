#include "shellstead/token_registry.hpp"
#include "shellstead/raii.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>
#ifdef _WIN32
#include "windows_util.hpp"
#else
#include "posix_util.hpp"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/vfs.h>
#endif
#endif

namespace shellstead {
namespace {

constexpr std::array<std::uint32_t, 64> kSha256K = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

struct Sha256Ctx {
    std::array<std::uint32_t, 8> state{
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U,
    };
    std::array<std::uint8_t, 64> block{};
    std::size_t block_len = 0;
    std::uint64_t total_bits = 0;

    void compress(const std::array<std::uint8_t, 64>& chunk) noexcept {
        std::array<std::uint32_t, 64> w{};
        for (std::size_t i = 0; i < 16; ++i) {
            const std::size_t off = i * 4;
            w.at(i) = (static_cast<std::uint32_t>(chunk.at(off)) << 24U) |
                      (static_cast<std::uint32_t>(chunk.at(off + 1)) << 16U) |
                      (static_cast<std::uint32_t>(chunk.at(off + 2)) << 8U) |
                      static_cast<std::uint32_t>(chunk.at(off + 3));
        }
        for (std::size_t i = 16; i < 64; ++i) {
            const std::uint32_t s0 = std::rotr(w.at(i - 15), 7) ^ std::rotr(w.at(i - 15), 18) ^ (w.at(i - 15) >> 3U);
            const std::uint32_t s1 = std::rotr(w.at(i - 2), 17) ^ std::rotr(w.at(i - 2), 19) ^ (w.at(i - 2) >> 10U);
            w.at(i) = w.at(i - 16) + s0 + w.at(i - 7) + s1;
        }
        std::uint32_t a = state.at(0);
        std::uint32_t b = state.at(1);
        std::uint32_t c = state.at(2);
        std::uint32_t d = state.at(3);
        std::uint32_t e = state.at(4);
        std::uint32_t f = state.at(5);
        std::uint32_t g = state.at(6);
        std::uint32_t h = state.at(7);
        for (std::size_t i = 0; i < 64; ++i) {
            const std::uint32_t s1 = std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 = h + s1 + ch + kSha256K.at(i) + w.at(i);
            const std::uint32_t s0 = std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = s0 + maj;
            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        state.at(0) += a;
        state.at(1) += b;
        state.at(2) += c;
        state.at(3) += d;
        state.at(4) += e;
        state.at(5) += f;
        state.at(6) += g;
        state.at(7) += h;
    }

    void update(std::span<const std::byte> data) noexcept {
        total_bits += static_cast<std::uint64_t>(data.size()) * 8ULL;
        std::size_t offset = 0;
        if (block_len > 0) {
            const std::size_t take = std::min(64UZ - block_len, data.size());
            for (std::size_t i = 0; i < take; ++i) {
                block.at(block_len + i) = std::to_integer<std::uint8_t>(data[offset + i]);
            }
            block_len += take;
            offset += take;
            if (block_len == 64UZ) {
                compress(block);
                block_len = 0;
            }
        }
        while (offset + 64UZ <= data.size()) {
            std::array<std::uint8_t, 64> chunk{};
            for (std::size_t i = 0; i < 64UZ; ++i) {
                chunk.at(i) = std::to_integer<std::uint8_t>(data[offset + i]);
            }
            compress(chunk);
            offset += 64UZ;
        }
        while (offset < data.size()) {
            block.at(block_len++) = std::to_integer<std::uint8_t>(data[offset++]);
        }
    }

    [[nodiscard]] Sha256Digest finalize() noexcept {
        block.at(block_len++) = 0x80U;
        if (block_len > 56UZ) {
            while (block_len < 64UZ) block.at(block_len++) = 0;
            compress(block);
            block_len = 0;
        }
        while (block_len < 56UZ) block.at(block_len++) = 0;
        for (std::size_t i = 0; i < 8; ++i) {
            block.at(56UZ + i) = static_cast<std::uint8_t>((total_bits >> ((7U - i) * 8U)) & 0xFFU);
        }
        compress(block);
        Sha256Digest out{};
        for (std::size_t i = 0; i < 8; ++i) {
            out.at(i * 4) = static_cast<std::uint8_t>((state.at(i) >> 24U) & 0xFFU);
            out.at(i * 4 + 1) = static_cast<std::uint8_t>((state.at(i) >> 16U) & 0xFFU);
            out.at(i * 4 + 2) = static_cast<std::uint8_t>((state.at(i) >> 8U) & 0xFFU);
            out.at(i * 4 + 3) = static_cast<std::uint8_t>(state.at(i) & 0xFFU);
        }
        secure_zero(std::as_writable_bytes(std::span<std::uint32_t, 8>(state)));
        secure_zero(std::as_writable_bytes(std::span<std::uint8_t, 64>(block)));
        block_len = 0;
        total_bits = 0;
        return out;
    }
};

[[nodiscard]] bool is_valid_token_format(std::string_view raw) noexcept {
    auto is_lower_hex = [](char ch) noexcept {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
    };
    if (raw.starts_with(TokenRegistry::token_prefix) && raw.size() == TokenRegistry::token_prefix.size() + 64UZ) {
        return std::ranges::all_of(raw.substr(TokenRegistry::token_prefix.size()), is_lower_hex);
    }
    if (raw.starts_with(TokenRegistry::external_token_prefix) &&
        raw.size() == TokenRegistry::external_token_prefix.size() + 64UZ) {
        return std::ranges::all_of(raw.substr(TokenRegistry::external_token_prefix.size()), is_lower_hex);
    }
    return false;
}

[[nodiscard]] int hex_nibble(char ch) noexcept {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
    if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
    return -1;
}

[[nodiscard]] bool is_hex_char(char ch) noexcept {
    return hex_nibble(ch) >= 0;
}

[[nodiscard]] std::int64_t now_epoch_ms() noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

#ifdef __linux__
struct ProcStatInfo {
    int ppid = -1;
    std::uint64_t starttime = 0;
};

[[nodiscard]] std::optional<ProcStatInfo> read_linux_proc_stat(int pid) noexcept {
    if (pid <= 0) return std::nullopt;
    try {
        std::ifstream in("/proc/" + std::to_string(pid) + "/stat");
        if (!in) return std::nullopt;
        std::string line;
        std::getline(in, line);
        const auto rparen = line.rfind(')');
        if (rparen == std::string::npos || rparen + 2 >= line.size()) return std::nullopt;
        // Fields after ") ": field 3=state, 4=ppid, ..., 22=starttime (index 0=state, 1=ppid, 19=starttime).
        std::string_view rest = std::string_view(line).substr(rparen + 2);
        int field = 0;
        ProcStatInfo info;
        bool got_ppid = false;
        bool got_start = false;
        while (!rest.empty() && field <= 20) {
            const auto sp = rest.find(' ');
            const auto token = sp == std::string_view::npos ? rest : rest.substr(0, sp);
            if (field == 1) {
                std::uint32_t parsed = 0;
                if (parse_uint(token, parsed) && parsed <= static_cast<std::uint32_t>(std::numeric_limits<int>::max())) {
                    info.ppid = static_cast<int>(parsed);
                    got_ppid = true;
                }
            } else if (field == 19) {
                std::uint64_t parsed = 0;
                if (parse_uint(token, parsed)) {
                    info.starttime = parsed;
                    got_start = true;
                }
            }
            if (sp == std::string_view::npos) break;
            rest.remove_prefix(sp + 1);
            ++field;
        }
        if (got_ppid && got_start) return info;
        return std::nullopt;
    } catch (...) {
        return std::nullopt;
    }
}
#endif

} // namespace

Sha256Digest sha256(std::span<const std::byte> data) noexcept {
    Sha256Ctx ctx;
    ctx.update(data);
    return ctx.finalize();
}

Sha256Digest hmac_sha256(std::span<const std::byte> key, std::span<const std::byte> data) noexcept {
    std::array<std::byte, 64> key_block{};
    if (key.size() > 64UZ) {
        const auto hashed = sha256(key);
        const auto src = std::as_bytes(std::span<const std::uint8_t, 32>(hashed));
        std::ranges::copy(src, key_block.begin());
    } else {
        std::ranges::copy(key, key_block.begin());
    }
    std::array<std::byte, 64> ipad{};
    std::array<std::byte, 64> opad{};
    for (std::size_t i = 0; i < 64UZ; ++i) {
        ipad.at(i) = key_block.at(i) ^ std::byte{0x36U};
        opad.at(i) = key_block.at(i) ^ std::byte{0x5cU};
    }
    Sha256Ctx inner;
    inner.update(ipad);
    inner.update(data);
    const auto inner_digest = inner.finalize();

    Sha256Ctx outer;
    outer.update(opad);
    outer.update(std::as_bytes(std::span<const std::uint8_t, 32>(inner_digest)));
    const auto result = outer.finalize();

    secure_zero(key_block);
    secure_zero(ipad);
    secure_zero(opad);
    return result;
}

bool constant_time_equal(const Sha256Digest& a, const Sha256Digest& b) noexcept {
    unsigned diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned>(a.at(i) ^ b.at(i));
    }
    return diff == 0;
}

bool is_tmpfs_directory(std::string_view dir) noexcept {
#ifdef __linux__
    constexpr std::uint64_t kTmpfsMagic = 0x01021994ULL;
    constexpr std::uint64_t kRamfsMagic = 0x858458f6ULL;
    struct statfs st{};
    const std::string path_str(dir);
    if (::statfs(path_str.c_str(), &st) != 0) return false;
    const auto ftype = static_cast<std::uint64_t>(st.f_type);
    return ftype == kTmpfsMagic || ftype == kRamfsMagic;
#else
    (void)dir;
    return false;
#endif
}

void write_exclusive_private_file(std::string_view path, std::string_view contents, bool fsync_parent_if_disk) {
    const auto parent = fs_string(fs_path(path).parent_path());
    private_directory(parent);
    const std::string path_str(path);
#ifdef _WIN32
    (void)fsync_parent_if_disk;
    const auto wide_path = win::wide(path_str);
    win::PrivateSecurity security;
    win::Handle fd(CreateFileW(wide_path.c_str(), GENERIC_WRITE, 0, security.get(), CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!fd) throw win::error("CreateFile(pane token)");
    DWORD written = 0;
    if (!WriteFile(fd.get(), contents.data(), static_cast<DWORD>(contents.size()), &written, nullptr) ||
        written != contents.size()) {
        fd.reset();
        DeleteFileW(wide_path.c_str());
        throw win::error("WriteFile(pane token)");
    }
#else
    const UniqueFd fd(posix::open_create_private(
        path_str.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (!fd) {
        throw std::runtime_error("cannot exclusively create pane token file");
    }
    ScopeExit cleanup_on_fail([&]() noexcept { ::unlink(path_str.c_str()); });
    std::size_t offset = 0;
    while (offset < contents.size()) {
        const auto remaining = contents.substr(offset);
        const auto n = ::write(fd.get(), remaining.data(), remaining.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw std::runtime_error("cannot write pane token file");
        offset += static_cast<std::size_t>(n);
    }
    const bool disk_backed = fsync_parent_if_disk && !is_tmpfs_directory(parent);
    if (disk_backed) {
        (void)::fsync(fd.get());
    }
    cleanup_on_fail.release();
    if (disk_backed) {
        const UniqueFd dir_fd(posix::open_directory(parent.c_str()));
        if (dir_fd) (void)::fsync(dir_fd.get());
    }
#endif
}

std::string read_private_token_file(std::string_view path) {
    if (path.empty()) return {};
#ifdef _WIN32
    auto out = read_private_file_line(path, "pane token file failed ownership or permission check");
    if (!is_valid_token_format(out)) {
        secure_zero(std::as_writable_bytes(std::span<char>(out.data(), out.size())));
        throw std::runtime_error("pane token file failed format validation");
    }
    return out;
#else
    const std::string path_str(path);
    const UniqueFd fd(posix::open_readonly(path_str.c_str(), O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC));
    if (!fd) throw std::runtime_error("cannot open pane token file");
    struct stat st{};
    if (::fstat(fd.get(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_nlink != 1 ||
        st.st_uid != ::geteuid() || (st.st_mode & 0077) != 0 || st.st_size <= 0 || st.st_size > 256) {
        throw std::runtime_error("pane token file failed ownership or permission check");
    }
    std::string out(static_cast<std::size_t>(st.st_size), '\0');
    std::size_t offset = 0;
    while (offset < out.size()) {
        const auto chunk = std::span<char>(out).subspan(offset);
        const auto n = ::read(fd.get(), chunk.data(), chunk.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        offset += static_cast<std::size_t>(n);
    }
    out.resize(offset);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    if (!is_valid_token_format(out)) {
        secure_zero(std::as_writable_bytes(std::span<char>(out.data(), out.size())));
        throw std::runtime_error("pane token file failed format validation");
    }
    return out;
#endif
}

void remove_token_file_best_effort(std::string_view path) noexcept {
    if (path.empty()) return;
    std::error_code ec;
    std::filesystem::remove(fs_path(path), ec);
}

// Assumes a single daemon owns panes_root (enforced by the socket ownership lock).
void sweep_orphan_pane_token_dirs(std::string_view panes_root, std::string_view current_run_id) noexcept {
    try {
        std::error_code ec;
        const auto root = fs_path(panes_root);
        if (!std::filesystem::is_directory(root, ec)) return;
        for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
            if (ec) break;
            const auto name = fs_string(entry.path().filename());
            if (name == current_run_id) continue;
            std::error_code rm_ec;
            std::filesystem::remove_all(entry.path(), rm_ec);
        }
    } catch (...) {}
}

TokenRegistry::TokenRegistry() {
    auto hex = random_hex(32);
    const ScopeExit zero_hex([&]() noexcept {
        secure_zero(std::as_writable_bytes(std::span<char>(hex.data(), hex.size())));
    });
    for (std::size_t i = 0; i < 32UZ; ++i) {
        const int hi = hex_nibble(hex.at(i * 2));
        const int lo = hex_nibble(hex.at(i * 2 + 1));
        key_.at(i) = static_cast<std::byte>((static_cast<unsigned>(hi) << 4U) | static_cast<unsigned>(lo));
    }
}

TokenRegistry::~TokenRegistry() noexcept {
    std::unique_lock lock(mutex_);
    active_.clear();
    by_pane_.clear();
    for (auto& slot : retired_) {
        secure_zero(std::as_writable_bytes(std::span<std::uint8_t, 32>(slot.digest)));
        slot.occupied = false;
    }
    secure_zero(key_);
}

void TokenRegistry::push_retired_locked(const Sha256Digest& digest, const ActiveEntry& entry, StaleReason reason) {
    auto& slot = retired_.at(retired_head_);
    slot.digest = digest;
    slot.session_id = entry.session_id;
    slot.pane_id = entry.pane_id;
    slot.slot = entry.slot;
    slot.own_generation = entry.generation;
    slot.reason = reason;
    slot.retired_at_ms = now_epoch_ms();
    slot.occupied = true;
    retired_head_ = (retired_head_ + 1) % retired_ring_capacity;
    if (retired_size_ < retired_ring_capacity) ++retired_size_;
}

std::string TokenRegistry::issue(std::string_view session_id, std::string_view pane_id,
                                 PaneSlot slot, PaneGeneration generation, int pane_pid) {
    std::string raw = std::string(token_prefix) + random_hex(32);
    auto digest = hmac_sha256(key_, std::as_bytes(std::span<const char>(raw.data(), raw.size())));
    const ScopeExit zero_digest([&digest]() noexcept {
        secure_zero(std::as_writable_bytes(std::span<std::uint8_t, 32>(digest)));
    });
    std::unique_lock lock(mutex_);
    if (const auto prev = by_pane_.find(pane_id); prev != by_pane_.end()) {
        if (const auto act = active_.find(prev->second); act != active_.end()) {
            push_retired_locked(act->first, act->second, StaleReason::respawned);
            active_.erase(act);
        }
        by_pane_.erase(prev);
    }
    active_.emplace(digest, ActiveEntry{PeerOrigin::pane, std::string(session_id), std::string(pane_id),
                                        slot, generation, pane_pid});
    by_pane_.emplace(std::string(pane_id), digest);
    return raw;
}

void TokenRegistry::set_pane_pid(std::string_view pane_id, int pane_pid) {
    if (pane_pid <= 0) return;
    std::unique_lock lock(mutex_);
    const auto prev = by_pane_.find(pane_id);
    if (prev == by_pane_.end()) return;
    if (const auto act = active_.find(prev->second); act != active_.end()) {
        act->second.pane_pid = pane_pid;
    }
}

std::string TokenRegistry::issue_external(std::string_view peer_id) {
    std::string raw = std::string(external_token_prefix) + random_hex(32);
    auto digest = hmac_sha256(key_, std::as_bytes(std::span<const char>(raw.data(), raw.size())));
    const ScopeExit zero_digest([&digest]() noexcept {
        secure_zero(std::as_writable_bytes(std::span<std::uint8_t, 32>(digest)));
    });
    std::unique_lock lock(mutex_);
    if (const auto prev = by_pane_.find(peer_id); prev != by_pane_.end()) {
        if (const auto act = active_.find(prev->second); act != active_.end()) {
            push_retired_locked(act->first, act->second, StaleReason::revoked);
            active_.erase(act);
        }
        by_pane_.erase(prev);
    }
    active_.emplace(digest, ActiveEntry{PeerOrigin::external, std::string(peer_id), std::string(peer_id),
                                        PaneSlot{0}, PaneGeneration{1}, -1});
    by_pane_.emplace(std::string(peer_id), digest);
    return raw;
}

void TokenRegistry::revoke_pane(std::string_view pane_id, StaleReason reason) {
    std::unique_lock lock(mutex_);
    const auto prev = by_pane_.find(pane_id);
    if (prev == by_pane_.end()) return;
    if (const auto act = active_.find(prev->second); act != active_.end()) {
        push_retired_locked(act->first, act->second, reason);
        active_.erase(act);
    }
    by_pane_.erase(prev);
}

ResolvedPeer TokenRegistry::resolve(std::string_view raw_token) const {
    const bool is_pane_tok = raw_token.starts_with(token_prefix) &&
        raw_token.size() == token_prefix.size() + 64UZ &&
        std::ranges::all_of(raw_token.substr(token_prefix.size()), is_hex_char);
    const bool is_ext_tok = raw_token.starts_with(external_token_prefix) &&
        raw_token.size() == external_token_prefix.size() + 64UZ &&
        std::ranges::all_of(raw_token.substr(external_token_prefix.size()), is_hex_char);
    if (!is_pane_tok && !is_ext_tok) {
        ResolvedPeer invalid;
        invalid.origin = PeerOrigin::external;
        invalid.state = TokenState::invalid;
        return invalid;
    }
    // key_ is immutable for the lifetime of TokenRegistry, so compute HMAC before taking shared_lock.
    auto digest = hmac_sha256(key_, std::as_bytes(std::span<const char>(raw_token.data(), raw_token.size())));
    const ScopeExit zero_digest([&digest]() noexcept {
        secure_zero(std::as_writable_bytes(std::span<std::uint8_t, 32>(digest)));
    });
    std::shared_lock lock(mutex_);
    if (const auto it = active_.find(digest); it != active_.end()) {
        ResolvedPeer live;
        live.origin = it->second.origin;
        live.state = TokenState::live;
        live.session_id = it->second.session_id;
        live.pane_id = it->second.pane_id;
        live.slot = it->second.slot;
        live.own_generation = it->second.generation;
        live.current_generation = it->second.generation;
        live.pane_pid = it->second.pane_pid;
        return live;
    }
    for (std::size_t i = 0; i < retired_size_; ++i) {
        // Walk newest-first so the most recent retirement wins if ever duplicated.
        const std::size_t idx = (retired_head_ + retired_ring_capacity - 1 - i) % retired_ring_capacity;
        const auto& entry = retired_.at(idx);
        if (!entry.occupied) continue;
        if (constant_time_equal(entry.digest, digest)) {
            ResolvedPeer stale;
            stale.origin = PeerOrigin::external;
            stale.state = TokenState::stale;
            stale.stale_reason = entry.reason;
            stale.session_id = entry.session_id;
            stale.pane_id = entry.pane_id;
            stale.slot = entry.slot;
            stale.own_generation = entry.own_generation;
            if (const auto live_it = by_pane_.find(entry.pane_id); live_it != by_pane_.end()) {
                if (const auto act = active_.find(live_it->second); act != active_.end()) {
                    stale.current_generation = act->second.generation;
                }
            }
            return stale;
        }
    }
    // Well-formed stp1_<64hex> not recognized by this daemon run's HMAC key:
    // treat as stale from a previous daemon run (read-only version.identity only;
    // all operational RPCs reject with stale_pane_token).
    ResolvedPeer restarted;
    restarted.origin = PeerOrigin::external;
    restarted.state = TokenState::stale;
    restarted.stale_reason = StaleReason::daemon_restarted;
    return restarted;
}

std::size_t TokenRegistry::active_count() const noexcept {
    std::shared_lock lock(mutex_);
    return active_.size();
}

std::size_t TokenRegistry::retired_count() const noexcept {
    std::shared_lock lock(mutex_);
    return retired_size_;
}

AncestryStatus AncestryCache::check_descendant(int peer_pid, int ancestor_pid) {
    if (peer_pid <= 0 || ancestor_pid <= 0) return AncestryStatus::unavailable;
    if (peer_pid == ancestor_pid) return AncestryStatus::ok;
#ifdef __linux__
    const auto peer_stat = read_linux_proc_stat(peer_pid);
    if (!peer_stat.has_value()) return AncestryStatus::unavailable;
    {
        std::scoped_lock lock(mutex_);
        for (const auto& entry : entries_) {
            if (entry.occupied && entry.pid == peer_pid && entry.starttime == peer_stat->starttime &&
                entry.ancestor_pid == ancestor_pid) {
                return entry.result ? AncestryStatus::ok : AncestryStatus::detached;
            }
        }
    }
    bool found = false;
    int cur = peer_stat->ppid;
    for (int depth = 0; depth < 32 && cur > 0; ++depth) {
        if (cur == ancestor_pid) {
            found = true;
            break;
        }
        if (cur <= 1) break;
        const auto next = read_linux_proc_stat(cur);
        if (!next.has_value() || next->ppid == cur) break;
        cur = next->ppid;
    }
    {
        std::scoped_lock lock(mutex_);
        auto& slot = entries_.at(next_slot_);
        slot = Entry{peer_pid, peer_stat->starttime, ancestor_pid, found, true};
        next_slot_ = (next_slot_ + 1) % capacity;
    }
    return found ? AncestryStatus::ok : AncestryStatus::detached;
#else
    return AncestryStatus::unavailable;
#endif
}

} // namespace shellstead
