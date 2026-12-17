#include "shellstead/error_codes.hpp"
#include "shellstead/protocol.hpp"
#include "shellstead/token_registry.hpp"
#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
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
    assert(to_hex(h_abc) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    // RFC 4231 Test Case 2: key = "Jefe", data = "what do ya want for nothing?"
    constexpr std::string_view key = "Jefe";
    constexpr std::string_view msg = "what do ya want for nothing?";
    const auto mac = hmac_sha256(
        std::as_bytes(std::span<const char>(key.data(), key.size())),
        std::as_bytes(std::span<const char>(msg.data(), msg.size())));
    assert(to_hex(mac) == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
}

void test_issue_revoke_respawn_and_retired_ring() {
    TokenRegistry reg;
    const auto tok1 = reg.issue("sess-1", "pane-1", PaneSlot{1}, PaneGeneration{1});
    assert(tok1.starts_with(TokenRegistry::token_prefix));
    assert(reg.active_count() == 1);

    const auto live = reg.resolve(tok1);
    assert(live.origin == PeerOrigin::pane);
    assert(live.state == TokenState::live);
    assert(live.session_id == "sess-1");
    assert(live.pane_id == "pane-1");
    assert(live.own_generation == PaneGeneration{1});

    // Re-issue for same pane rotates generation with zero grace window.
    const auto tok2 = reg.issue("sess-1", "pane-1", PaneSlot{1}, PaneGeneration{2});
    assert(tok2 != tok1);
    const auto old_res = reg.resolve(tok1);
    assert(old_res.origin == PeerOrigin::external);
    assert(old_res.state == TokenState::stale);
    assert(old_res.stale_reason == StaleReason::respawned);
    assert(old_res.own_generation == PaneGeneration{1});
    assert(old_res.current_generation == PaneGeneration{2});

    const auto new_res = reg.resolve(tok2);
    assert(new_res.state == TokenState::live);
    assert(new_res.own_generation == PaneGeneration{2});

    // Revoke on exit clears active entry immediately (zero grace window).
    reg.revoke_pane("pane-1", StaleReason::exited);
    assert(reg.active_count() == 0);
    const auto exited = reg.resolve(tok2);
    assert(exited.state == TokenState::stale);
    assert(exited.stale_reason == StaleReason::exited);
    assert(exited.current_generation == PaneGeneration{0});

    // Invalid token shapes are rejected as invalid.
    assert(reg.resolve("").state == TokenState::invalid);
    assert(reg.resolve("not-a-token").state == TokenState::invalid);
    assert(reg.resolve("stp1_zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz").state ==
           TokenState::invalid);

    // Unknown well-formed stp1_ token from another run maps to daemon_restarted.
    const std::string other_run = "stp1_" + std::string(64, 'a');
    const auto restarted = reg.resolve(other_run);
    assert(restarted.state == TokenState::stale);
    assert(restarted.stale_reason == StaleReason::daemon_restarted);

    // Retired ring caps cleanly at 128 entries under wraparound.
    for (std::uint64_t i = 0; i < 160; ++i) {
        const std::string pid = "ring-pane-" + std::to_string(i);
        (void)reg.issue("sess-r", pid, PaneSlot{i + 10}, PaneGeneration{1});
        reg.revoke_pane(pid, StaleReason::closed);
    }
    assert(reg.retired_count() == TokenRegistry::retired_ring_capacity);
}

void test_rotation_under_load_tsan() {
    TokenRegistry reg;
    std::atomic<bool> stop{false};
    const auto stable_tok = reg.issue("s-stable", "p-stable", PaneSlot{1}, PaneGeneration{1});
    std::vector<std::thread> readers;
    for (int t = 0; t < 4; ++t) {
        readers.emplace_back([&] {
            while (!stop.load(std::memory_order_acquire)) {
                const auto r = reg.resolve(stable_tok);
                assert(r.state == TokenState::live);
                assert(r.pane_id == "p-stable");
            }
        });
    }
    for (std::uint64_t gen = 1; gen <= 200; ++gen) {
        const auto tok = reg.issue("s-rot", "p-rot", PaneSlot{2}, PaneGeneration{gen});
        const auto r = reg.resolve(tok);
        assert(r.state == TokenState::live);
        assert(r.own_generation == PaneGeneration{gen});
        if (gen % 5 == 0) {
            reg.revoke_pane("p-rot", StaleReason::exited);
        }
    }
    stop.store(true, std::memory_order_release);
    for (auto& th : readers) th.join();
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
    assert(read_private_token_file(fs_string(tok_path)) == secret);

    // O_CREAT|O_EXCL must reject overwriting an existing token file.
    bool collision_rejected = false;
    try {
        write_exclusive_private_file(fs_string(tok_path), "overwrite\n", false);
    } catch (const std::exception&) {
        collision_rejected = true;
    }
    assert(collision_rejected);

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
    assert(symlink_rejected);

    // Group/world-readable file must be rejected on read.
    assert(::chmod(fs_string(tok_path).c_str(), 0644) == 0);
    bool perm_rejected = false;
    try {
        (void)read_private_token_file(fs_string(tok_path));
    } catch (const std::exception&) {
        perm_rejected = true;
    }
    assert(perm_rejected);
#endif

    sweep_orphan_pane_token_dirs(fs_string(panes_root), "cur-run-id");
    assert(!std::filesystem::exists(old_run));
    assert(std::filesystem::exists(cur_run));
    std::filesystem::remove_all(base);
}

void test_secret_leak_canary_and_ancestry() {
    const std::string pane_tok = "stp1_" + random_hex(32);
    const std::string daemon_tok = random_hex(32);
    const auto err = failure("auth failed for " + pane_tok + " and " + daemon_tok, error_code::stale_pane_token);
    const auto wire = err.dump();
    assert(wire.find(pane_tok) == std::string::npos);
    assert(wire.find(daemon_tok) == std::string::npos);
    assert(wire.find("[REDACTED]") != std::string::npos);

    AncestryCache cache;
    const int self_pid = current_process_id();
    assert(cache.is_descendant_of(self_pid, self_pid));
#ifdef __linux__
    const int parent_pid = static_cast<int>(::getppid());
    if (parent_pid > 1) {
        assert(cache.is_descendant_of(self_pid, parent_pid));
        assert(cache.is_descendant_of(self_pid, parent_pid)); // cache hit
    }
#endif
}

} // namespace

int main() {
    test_sha256_and_hmac_vectors();
    test_issue_revoke_respawn_and_retired_ring();
    test_rotation_under_load_tsan();
    test_exclusive_token_files_and_orphan_sweep();
    test_secret_leak_canary_and_ancestry();
    std::cout << "PASS: token_registry_test\n";
    return 0;
}
