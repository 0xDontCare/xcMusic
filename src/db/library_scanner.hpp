#pragma once

#include "db/database.hpp"

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

namespace xcm {

class LibraryScanner {
public:
    LibraryScanner() = default;
    ~LibraryScanner();

    LibraryScanner(const LibraryScanner&) = delete;
    LibraryScanner& operator=(const LibraryScanner&) = delete;

    // Synchronous multi-threaded scan (blocks until complete; returns number of indexed tracks)
    size_t scan_directories_sync(DatabaseManager& db, const std::vector<std::string>& folders);

    // Asynchronous background scan (non-blocking for UI)
    void start_async_scan(DatabaseManager& db, const std::vector<std::string>& folders);
    void stop();

    bool   is_scanning() const noexcept { return scanning_.load(std::memory_order_acquire); }
    size_t files_discovered() const noexcept { return discovered_count_.load(std::memory_order_relaxed); }
    size_t files_processed() const noexcept { return processed_count_.load(std::memory_order_relaxed); }
    size_t files_rejected() const noexcept { return rejected_count_.load(std::memory_order_relaxed); }

    // Returns true once after an async scan finishes so the UI can reload tracks from SQLite
    bool consume_scan_completed() noexcept {
        return scan_completed_.exchange(false, std::memory_order_acq_rel);
    }

    // Parse and validate a single audio file's signature, codec stream & TagLib metadata into DbTrackRecord
    static bool scan_single_file(const std::string& filepath,
                                 DbTrackRecord& out_rec,
                                 std::string* out_error = nullptr);

    // Check if a file is a candidate audio file by magic signature or known extension
    static bool is_supported_audio_file(const std::string& filepath);

    // Extract embedded cover art (or folder cover.jpg/png) decoded as 8-bit RGBA pixels
    // and optionally write/resolve a local file:// URI for MPRIS2 mpris:artUrl
    static bool extract_cover_art_rgba(const std::string& filepath,
                                       int& out_width,
                                       int& out_height,
                                       std::vector<uint8_t>& out_rgba,
                                       std::string* out_art_uri = nullptr);

private:
    std::atomic<bool>   scanning_{false};
    std::atomic<bool>   cancel_requested_{false};
    std::atomic<bool>   scan_completed_{false};
    std::atomic<size_t> discovered_count_{0};
    std::atomic<size_t> processed_count_{0};
    std::atomic<size_t> rejected_count_{0};
    std::thread         worker_thread_;
};

} // namespace xcm
