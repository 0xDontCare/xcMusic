#pragma once

#include "db/database.hpp"

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

namespace xcm {

struct TrackTagUpdate {
    uint32_t    field_mask     = 0; // Bitmask of MetadataOverrideBits to write
    std::string title;
    std::string artist;
    std::string album;
    std::string album_artist;
    std::string genre;
    std::string composer;
    std::string publisher;
    std::string comment;
    int         year           = 0;
    int         track_num      = 0;
    int         disc_num       = 1;
    float       tag_bpm        = 0.0f;  // <= 0 clears BPM tag
    bool        has_key_str    = false;
    std::string key_str;                // e.g. "8A", empty clears INITIALKEY
    bool        has_album_gain = false;
    float       album_gain_db  = 0.0f;
    bool        has_album_peak = false;
    float       album_peak     = 0.0f;
    bool        has_track_gain = false;
    float       track_gain_db  = 0.0f;
    bool        has_track_peak = false;
    float       track_peak     = 0.0f;
};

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

    // Permanently write selected metadata fields to an audio file via TagLib::FileRef::save()
    static bool write_tags_to_file(const std::string& filepath,
                                   const TrackTagUpdate& update,
                                   std::string* out_error = nullptr);

    // Parse Camelot ("1A".."12B") or musical key ("Am", "C", "F#m", "Bb maj") into 0..23 (-1 if invalid)
    static int parse_camelot_key_tag(const std::string& key_str);

    // RFC 7845 Opus R128_*_GAIN Q7.8 (-23 LUFS) <-> ReplayGain 2.0 (-18 LUFS) helpers
    static std::string format_r128_q78_gain(float replaygain_db);
    static bool        parse_r128_q78_gain(const std::string& raw, float& out_replaygain_db);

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
