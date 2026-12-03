#pragma once
#include "shellstead/protocol.hpp"
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <string>

namespace shellstead {

// Owns all layout writes/deletes on one worker. Callers provide immutable layout
// snapshots; no model references or model locks cross this boundary.
class LayoutStore {
public:
    struct Options {
        std::function<void(const std::string&, const std::string&)> writer;
        std::function<void(const std::string&)> remover;
        std::chrono::milliseconds retry_initial{100};
        std::chrono::milliseconds retry_max{5000};
    };
    explicit LayoutStore(std::string path);
    LayoutStore(std::string path, Options options);
    ~LayoutStore() noexcept;
    LayoutStore(const LayoutStore&) = delete;
    LayoutStore& operator=(const LayoutStore&) = delete;
    LayoutStore(LayoutStore&&) = delete;
    LayoutStore& operator=(LayoutStore&&) = delete;

    // Pending saves coalesce: their futures acknowledge the newest snapshot in
    // that batch, never an older one. A future reports the first attempt's error
    // immediately; the latest failed operation continues retrying in the worker.
    std::shared_future<Json> submit(Json layout);
    // Cancels older pending saves and deletes only after any active write ends.
    // A later submit is allowed to recreate the file after this barrier.
    std::shared_future<Json> clear();
    // Wait for the latest queued operation; retry a previously failed attempt
    // immediately. This method returns a future and never waits under a caller's
    // model lock. Its result is a normal protocol success/failure envelope.
    [[nodiscard]] std::shared_future<Json> flush();
    [[nodiscard]] Json status() const;

    // Stop accepting changes, interrupt backoff, and attempt remaining queued
    // operations once before joining. Destruction only cancels queued work and
    // joins; it never starts a retry or performs an implicit save. Filesystem
    // calls already in progress cannot be forcibly interrupted or time-bounded.
    void shutdown() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
