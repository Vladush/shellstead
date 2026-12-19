#include "shellstead/error_codes.hpp"
#include "shellstead/protocol.hpp"
#include "shellstead/token_registry.hpp"
#include "test_support.hpp"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace shellstead;
using shellstead::test::require;

namespace {

std::string to_hex(const Sha256Digest& digest) {
    constexpr std::string_view hex = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (const auto b : digest) {
        out.push_back(hex.at(b >> 4U));
        out.push_back(hex.at(b & 15U));
    }
    return out;
}

void test_sha256_and_hmac_vectors() {
    // NIST FIPS 180-4 SHA-256("abc")
    constexpr std::string_view abc = "abc";
    const auto h_abc = sha256(std::as_bytes(std::span<const char>(abc.data(), abc.size())));
    require(to_hex(h_abc) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            "SHA-256 test vector mismatch");

    // RFC 4231 Test Case 2: key = "Jefe", data = "what do ya want for nothing?"
    constexpr std::string_view key = "Jefe";
    constexpr std::string_view msg = "what do ya want for nothing?";
    const auto mac = hmac_sha256(
        std::as_bytes(std::span<const char>(key.data(), key.size())),
        std::as_bytes(std::span<const char>(msg.data(), msg.size())));
    require(to_hex(mac) == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843",
            "HMAC-SHA256 test vector mismatch");
}

void test_issue_revoke_respawn_and_retired_ring() {
    TokenRegistry reg;
    const auto tok1 = reg.issue("sess-1", "pane-1", PaneSlot{1}, PaneGeneration{1});
    require(tok1.starts_with(TokenRegistry::token_prefix), "issued token prefix");
    require(reg.active_count() == 1, "active count after issue");

    const auto live = reg.resolve(tok1);
    require(live.origin == PeerOrigin::pane, "live origin");
    require(live.state == TokenState::live, "live state");
    require(live.session_id == "sess-1", "live session_id");
    require(live.pane_id == "pane-1", "live pane_id");
    require(live.own_generation == PaneGeneration{1}, "live generation");

    // Re-issue for same pane rotates generation with zero grace window.
    const auto tok2 = reg.issue("sess-1", "pane-1", PaneSlot{1}, PaneGeneration{2});
    require(tok2 != tok1, "rotated token differs");
    const auto old_res = reg.resolve(tok1);
    require(old_res.origin == PeerOrigin::external, "rotated old token origin");
    require(old_res.state == TokenState::stale, "rotated old token stale");
    require(old_res.stale_reason == StaleReason::respawned, "rotated old token reason");
    require(old_res.own_generation == PaneGeneration{1}, "rotated old token own gen");
    require(old_res.current_generation == PaneGeneration{2}, "rotated old token current gen");

    const auto new_res = reg.resolve(tok2);
    require(new_res.state == TokenState::live, "new token live");
    require(new_res.own_generation == PaneGeneration{2}, "new token generation");

    // Revoke on exit clears active entry immediately (zero grace window).
    reg.revoke_pane("pane-1", StaleReason::exited);
    require(reg.active_count() == 0, "active count after revoke");
    const auto exited = reg.resolve(tok2);
    require(exited.state == TokenState::stale, "revoked token stale");
    require(exited.stale_reason == StaleReason::exited, "revoked token reason");
    require(exited.current_generation == PaneGeneration{0}, "revoked token current gen");

    // Invalid token shapes are rejected as invalid.
    require(reg.resolve("").state == TokenState::invalid, "empty token invalid");
    require(reg.resolve("not-a-token").state == TokenState::invalid, "malformed token invalid");
    require(reg.resolve("stp1_zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz").state ==
                TokenState::invalid,
            "non-hex token invalid");

    // Unknown well-formed stp1_ token from another run maps to daemon_restarted.
    const std::string other_run = "stp1_" + std::string(64, 'a');
    const auto restarted = reg.resolve(other_run);
    require(restarted.state == TokenState::stale, "other run token stale");
    require(restarted.stale_reason == StaleReason::daemon_restarted, "other run token reason");

    // Retired ring caps cleanly at 128 entries under wraparound.
    for (std::uint64_t i = 0; i < 160; ++i) {
        const std::string pid = "ring-pane-" + std::to_string(i);
        (void)reg.issue("sess-r", pid, PaneSlot{i + 10}, PaneGeneration{1});
        reg.revoke_pane(pid, StaleReason::closed);
    }
    require(reg.retired_count() == TokenRegistry::retired_ring_capacity, "retired ring capacity");
}

void test_rotation_under_load_tsan() {
    TokenRegistry reg;
    std::atomic<bool> stop{false};
    std::atomic<bool> reader_failed{false};
    const auto stable_tok = reg.issue("s-stable", "p-stable", PaneSlot{1}, PaneGeneration{1});
    std::vector<std::thread> readers;
    for (int t = 0; t < 4; ++t) {
        readers.emplace_back([&] {
            while (!stop.load(std::memory_order_acquire)) {
                const auto r = reg.resolve(stable_tok);
                if (r.state != TokenState::live || r.pane_id != "p-stable") {
                    reader_failed.store(true, std::memory_order_relaxed);
                    break;
                }
            }
        });
    }
    for (std::uint64_t gen = 1; gen <= 200; ++gen) {
        const auto tok = reg.issue("s-rot", "p-rot", PaneSlot{2}, PaneGeneration{gen});
        const auto r = reg.resolve(tok);
        require(r.state == TokenState::live, "rotated token live during load");
        require(r.own_generation == PaneGeneration{gen}, "rotated token gen during load");
        if (gen % 5 == 0) {
            reg.revoke_pane("p-rot", StaleReason::exited);
        }
    }
    stop.store(true, std::memory_order_release);
    for (auto& th : readers) th.join();
    require(!reader_failed.load(std::memory_order_relaxed), "reader observed invalid stable token during rotation");
}

void test_exclusive_token_files_and_orphan_sweep() {
    const auto base = std::filesystem::temp_directory_path() / ("shellstead-tok-test-" + uuid());
    const auto panes_root = base / "panes";
    const auto old_run = panes_root / "old-run-id";
    const auto cur_run = panes_root / "cur-run-id";
    private_directory(fs_string(base));
    private_directory(fs_string(panes_root));
    private_directory(fs_string(old_run));
    private_directory(fs_string(cur_run));
    const auto old_file = old_run / "orphan.tok";
    write_exclusive_private_file(fs_string(old_file), "stp1_0123456789abcdef\n", false);

    const auto tok_path = cur_run / "pane-1-1.tok";
    const std::string secret = "stp1_" + random_hex(32);
    write_exclusive_private_file(fs_string(tok_path), secret + "\n", false);
    require(read_private_token_file(fs_string(tok_path)) == secret, "pane token file round-trip");

    // O_CREAT|O_EXCL must reject overwriting an existing token file.
    bool collision_rejected = false;
    try {
        write_exclusive_private_file(fs_string(tok_path), "overwrite\n", false);
    } catch (const std::exception&) {
        collision_rejected = true;
    }
    require(collision_rejected, "existing token file overwrite must be rejected");

#ifndef _WIN32
    // Symlink target must be rejected on read (O_NOFOLLOW).
    const auto link_path = cur_run / "symlink.tok";
    std::filesystem::create_symlink(tok_path, link_path);
    bool symlink_rejected = false;
    try {
        (void)read_private_token_file(fs_string(link_path));
    } catch (const std::exception&) {
        symlink_rejected = true;
    }
    require(symlink_rejected, "symlink token file must be rejected");

    // Group/world-readable file must be rejected on read.
    require(::chmod(fs_string(tok_path).c_str(), 0644) == 0, "chmod token file to 0644");
    bool perm_rejected = false;
    try {
        (void)read_private_token_file(fs_string(tok_path));
    } catch (const std::exception&) {
        perm_rejected = true;
    }
    require(perm_rejected, "world-readable token file must be rejected");
#endif

    sweep_orphan_pane_token_dirs(fs_string(panes_root), "cur-run-id");
    require(!std::filesystem::exists(old_run), "orphan run dir must be removed");
    require(std::filesystem::exists(cur_run), "current run dir must remain");
    std::filesystem::remove_all(base);
}

void test_secret_leak_canary_and_ancestry() {
    const std::string pane_tok = "stp1_" + random_hex(32);
    const std::string daemon_tok = random_hex(32);
    const auto err = failure("auth failed for " + pane_tok + " and " + daemon_tok, error_code::stale_pane_token);
    const auto wire = err.dump();
    require(wire.find(pane_tok) == std::string::npos, "pane token must be redacted from error");
    require(wire.find(daemon_tok) == std::string::npos, "daemon token must be redacted from error");
    require(wire.find("[REDACTED]") != std::string::npos, "redaction marker present");

    AncestryCache cache;
    const int self_pid = current_process_id();
    require(cache.is_descendant_of(self_pid, self_pid), "self is descendant of self");
#ifdef __linux__
    const int parent_pid = static_cast<int>(::getppid());
    if (parent_pid > 1) {
        require(cache.is_descendant_of(self_pid, parent_pid), "self is descendant of parent");
        require(cache.is_descendant_of(self_pid, parent_pid), "ancestry cache hit");
    }
#endif
}

} // namespace

int main() {
    try {
        test_sha256_and_hmac_vectors();
        test_issue_revoke_respawn_and_retired_ring();
        test_rotation_under_load_tsan();
        test_exclusive_token_files_and_orphan_sweep();
        test_secret_leak_canary_and_ancestry();
    } catch (const std::exception& error) {
        std::cerr << "token registry test: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
    std::cout << "PASS: token_registry_test\n";
    return 0;
}
