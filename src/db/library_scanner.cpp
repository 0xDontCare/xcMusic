#include "db/library_scanner.hpp"
#include "audio/decoder.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <unistd.h>

#include <fileref.h>
#include <tag.h>
#include <tbytevector.h>
#include <tpropertymap.h>
#include <tvariant.h>

#include "stb_image.h"

namespace xcm {

namespace {

int64_t file_time_to_unix_sec(std::filesystem::file_time_type ftime) {
    using namespace std::chrono;
    auto sctp = time_point_cast<seconds>(ftime - std::filesystem::file_time_type::clock::now() + system_clock::now());
    return sctp.time_since_epoch().count();
}

int64_t current_unix_sec() {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

// Parse Camelot key string ("1A".."12A", "1B".."12B") or musical key into 0..23
int parse_camelot_key_tag(const std::string& key_str) {
    if (key_str.empty()) return -1;
    std::string u;
    for (char c : key_str) {
        if (!std::isspace(static_cast<unsigned char>(c))) {
            u.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        }
    }
    if (u.size() >= 2 && (u.back() == 'A' || u.back() == 'B')) {
        int num = std::atoi(u.substr(0, u.size() - 1).c_str());
        if (num >= 1 && num <= 12) {
            return (u.back() == 'B' ? 12 : 0) + (num - 1);
        }
    }
    return -1;
}

bool decode_rgba_and_downsample(const unsigned char* raw_pixels, int w, int h,
                                int& out_w, int& out_h, std::vector<uint8_t>& out_rgba) {
    if (!raw_pixels || w <= 0 || h <= 0) return false;

    constexpr int kMaxDim = 256;
    if (w <= kMaxDim && h <= kMaxDim) {
        out_w = w;
        out_h = h;
        out_rgba.assign(raw_pixels, raw_pixels + static_cast<size_t>(w * h * 4));
        return true;
    }

    float scale = static_cast<float>(kMaxDim) / static_cast<float>(std::max(w, h));
    out_w = std::max(1, static_cast<int>(std::round(w * scale)));
    out_h = std::max(1, static_cast<int>(std::round(h * scale)));
    out_rgba.resize(static_cast<size_t>(out_w * out_h * 4));

    for (int y = 0; y < out_h; ++y) {
        int sy = std::clamp(static_cast<int>((y + 0.5f) / scale), 0, h - 1);
        for (int x = 0; x < out_w; ++x) {
            int sx = std::clamp(static_cast<int>((x + 0.5f) / scale), 0, w - 1);
            const unsigned char* src = raw_pixels + (sy * w + sx) * 4;
            uint8_t* dst = out_rgba.data() + (y * out_w + x) * 4;
            dst[0] = src[0];
            dst[1] = src[1];
            dst[2] = src[2];
            dst[3] = src[3];
        }
    }
    return true;
}

std::string cache_embedded_cover_bytes(const char* data, size_t len) {
    if (!data || len < 8) return "";
    const auto* u = reinterpret_cast<const uint8_t*>(data);
    const char* ext = ".img";
    if (u[0] == 0x89 && u[1] == 'P' && u[2] == 'N' && u[3] == 'G') {
        ext = ".png";
    } else if (u[0] == 0xFF && u[1] == 0xD8) {
        ext = ".jpg";
    } else if (u[0] == 'B' && u[1] == 'M') {
        ext = ".bmp";
    }

    namespace fs = std::filesystem;
    std::error_code ec;
    const char* xdg_run = std::getenv("XDG_RUNTIME_DIR");
    fs::path dir = (xdg_run && xdg_run[0] != '\0' && fs::is_directory(xdg_run, ec))
                       ? fs::path(xdg_run)
                       : fs::temp_directory_path(ec);
    char fname[64];
    std::snprintf(fname, sizeof(fname), "xcmusic_cover_%u%s", static_cast<unsigned int>(getuid()), ext);
    fs::path out_path = dir / fname;

    std::ofstream ofs(out_path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return "";
    ofs.write(data, static_cast<std::streamsize>(len));
    if (!ofs.good()) return "";
    return std::string("file://") + out_path.string();
}

} // namespace

LibraryScanner::~LibraryScanner() {
    stop();
}

void LibraryScanner::stop() {
    cancel_requested_.store(true, std::memory_order_release);
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    scanning_.store(false, std::memory_order_release);
}

bool LibraryScanner::is_supported_audio_file(const std::string& filepath) {
    // Reject obvious non-audio metadata/playlist/image files quickly, then check magic signature
    std::string ext = to_lower_ascii(std::filesystem::path(filepath).extension().string());
    if (ext == ".jpg" || ext == ".jpeg" || ext == ".png" || ext == ".gif" ||
        ext == ".bmp" || ext == ".webp" || ext == ".txt" || ext == ".md"  ||
        ext == ".cue" || ext == ".log"  || ext == ".m3u" || ext == ".m3u8"||
        ext == ".db"  || ext == ".sqlite" || ext == ".json" || ext == ".xml" ||
        ext == ".html"|| ext == ".pdf"  || ext == ".zip" || ext == ".tar") {
        return false;
    }

    AudioFormatProbe probe = TrackDecoder::probe_magic_signature(filepath);
    return probe.signature_valid && probe.format != AudioCodecFormat::Unknown;
}

bool LibraryScanner::scan_single_file(const std::string& filepath,
                                      DbTrackRecord& out_rec,
                                      std::string* out_error) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::exists(filepath, ec) || !fs::is_regular_file(filepath, ec)) {
        if (out_error) *out_error = "File does not exist: " + filepath;
        return false;
    }

    fs::path canon_p = fs::weakly_canonical(filepath, ec);
    std::string canon_str = ec ? filepath : canon_p.string();

    // Validate magic signature AND actual codec decodability before indexing
    AudioStreamInfo decoded_info{};
    if (!TrackDecoder::is_decodable_audio_file(canon_str, &decoded_info, out_error)) {
        return false;
    }

    uint64_t fsize = fs::file_size(canon_str, ec);
    auto ftime = fs::last_write_time(canon_str, ec);
    int64_t mtime = ec ? current_unix_sec() : file_time_to_unix_sec(ftime);

    out_rec = DbTrackRecord{};
    out_rec.filepath       = canon_str;
    out_rec.mtime          = mtime;
    out_rec.file_size      = fsize;
    out_rec.track_id       = DatabaseManager::compute_track_id(canon_str, mtime);
    out_rec.title          = canon_p.stem().string();
    out_rec.artist         = "Unknown Artist";
    out_rec.album          = canon_p.parent_path().filename().string();
    if (out_rec.album.empty()) out_rec.album = "Unknown Album";
    out_rec.genre          = "Unknown";
    out_rec.year           = 0;
    out_rec.track_num      = 0;
    out_rec.disc_num       = 1;
    out_rec.duration_sec   = decoded_info.duration_sec;
    out_rec.bitrate_kbps   = decoded_info.bitrate_kbps;
    out_rec.sample_rate    = decoded_info.sample_rate_hz;
    out_rec.channels       = decoded_info.channels;
    out_rec.rating         = 0;

    // Seed deterministic initial BPM/Key/Energy from track_id until Phase 5 MIR STFT analysis runs
    out_rec.nominal_bpm    = 96.0f + static_cast<float>(out_rec.track_id % 42);
    out_rec.camelot_key    = static_cast<uint8_t>((out_rec.track_id >> 12) % 24);
    out_rec.global_energy  = 0.55f + 0.35f * static_cast<float>((out_rec.track_id >> 20) & 0xFF) / 255.0f;
    out_rec.vocal_activity = 0.15f + 0.55f * static_cast<float>((out_rec.track_id >> 8) & 0xFF) / 255.0f;

    TagLib::FileRef fref(canon_str.c_str());
    if (!fref.isNull()) {
        if (TagLib::Tag* tag = fref.tag()) {
            std::string t_title  = tag->title().to8Bit(true);
            std::string t_artist = tag->artist().to8Bit(true);
            std::string t_album  = tag->album().to8Bit(true);
            std::string t_genre  = tag->genre().to8Bit(true);

            if (!t_title.empty())  out_rec.title  = t_title;
            if (!t_artist.empty()) out_rec.artist = t_artist;
            if (!t_album.empty())  out_rec.album  = t_album;
            if (!t_genre.empty())  out_rec.genre  = t_genre;
            if (tag->year() > 0)   out_rec.year   = static_cast<int>(tag->year());
            if (tag->track() > 0)  out_rec.track_num = static_cast<int>(tag->track());

            // Check PropertyMap for DISCNUMBER, BPM, and INITIALKEY/KEY tags
            TagLib::PropertyMap props = tag->properties();
            for (const char* dname : {"DISCNUMBER", "DISC", "TPOS"}) {
                if (props.contains(dname) && !props[dname].isEmpty()) {
                    int dval = std::atoi(props[dname].front().to8Bit(true).c_str());
                    if (dval >= 1 && dval <= 99) {
                        out_rec.disc_num = dval;
                        break;
                    }
                }
            }
            if (props.contains("BPM") && !props["BPM"].isEmpty()) {
                float bpm_val = std::strtof(props["BPM"].front().to8Bit(true).c_str(), nullptr);
                if (bpm_val >= 50.0f && bpm_val <= 220.0f) {
                    out_rec.nominal_bpm = bpm_val;
                }
            }
            for (const char* kname : {"INITIALKEY", "KEY"}) {
                if (props.contains(kname) && !props[kname].isEmpty()) {
                    int ck = parse_camelot_key_tag(props[kname].front().to8Bit(true));
                    if (ck >= 0 && ck < 24) {
                        out_rec.camelot_key = static_cast<uint8_t>(ck);
                        break;
                    }
                }
            }
        }
        if (TagLib::AudioProperties* aprops = fref.audioProperties()) {
            if (aprops->lengthInMilliseconds() > 0) {
                out_rec.duration_sec = static_cast<double>(aprops->lengthInMilliseconds()) / 1000.0;
            }
            if (aprops->bitrate() > 0)    out_rec.bitrate_kbps = aprops->bitrate();
            if (aprops->sampleRate() > 0) out_rec.sample_rate  = aprops->sampleRate();
            if (aprops->channels() > 0)   out_rec.channels     = aprops->channels();
        }
    }

    out_rec.artist_hash = DatabaseManager::compute_string_hash32(
        DatabaseManager::normalize_for_hash(out_rec.artist));
    out_rec.album_hash  = DatabaseManager::compute_string_hash32(
        DatabaseManager::normalize_for_hash(out_rec.album));

    return true;
}

size_t LibraryScanner::scan_directories_sync(DatabaseManager& db, const std::vector<std::string>& folders) {
    namespace fs = std::filesystem;

    discovered_count_.store(0, std::memory_order_relaxed);
    processed_count_.store(0, std::memory_order_relaxed);
    rejected_count_.store(0, std::memory_order_relaxed);

    // 1. Collect all supported audio files across watched directories
    std::vector<std::string> audio_files;
    for (const auto& folder : folders) {
        if (cancel_requested_.load(std::memory_order_acquire)) break;
        std::error_code ec;
        if (!fs::exists(folder, ec) || !fs::is_directory(folder, ec)) continue;

        auto iter = fs::recursive_directory_iterator(
            folder, fs::directory_options::skip_permission_denied, ec);
        for (const auto& entry : iter) {
            if (cancel_requested_.load(std::memory_order_acquire)) break;
            std::error_code file_ec;
            if (!entry.is_regular_file(file_ec)) continue;
            std::string fpath = entry.path().string();
            std::string ext = to_lower_ascii(entry.path().extension().string());
            if (ext == ".jpg" || ext == ".jpeg" || ext == ".png" || ext == ".gif" ||
                ext == ".bmp" || ext == ".webp" || ext == ".txt" || ext == ".md"  ||
                ext == ".cue" || ext == ".log"  || ext == ".m3u" || ext == ".m3u8"||
                ext == ".db"  || ext == ".sqlite" || ext == ".json" || ext == ".xml" ||
                ext == ".html"|| ext == ".pdf"  || ext == ".zip" || ext == ".tar") {
                continue;
            }
            if (is_supported_audio_file(fpath)) {
                audio_files.push_back(std::move(fpath));
                discovered_count_.fetch_add(1, std::memory_order_relaxed);
            } else {
                rejected_count_.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }

    if (audio_files.empty()) {
        int64_t now = current_unix_sec();
        for (const auto& folder : folders) {
            db.update_folder_scan_time(folder, now);
        }
        return 0;
    }

    // 2. Parse TagLib metadata across worker thread pool
    const unsigned int hw_threads = std::max(2u, std::min(8u, std::thread::hardware_concurrency()));
    const size_t num_workers = std::min<size_t>(hw_threads, audio_files.size());

    std::atomic<size_t> next_file_idx{0};
    std::mutex results_mutex;
    std::vector<DbTrackRecord> parsed_records;
    parsed_records.reserve(audio_files.size());

    auto worker_fn = [&]() {
        std::vector<DbTrackRecord> local_batch;
        local_batch.reserve(64);

        while (!cancel_requested_.load(std::memory_order_acquire)) {
            size_t idx = next_file_idx.fetch_add(1, std::memory_order_relaxed);
            if (idx >= audio_files.size()) break;

            DbTrackRecord rec;
            if (scan_single_file(audio_files[idx], rec)) {
                local_batch.push_back(std::move(rec));
            } else {
                rejected_count_.fetch_add(1, std::memory_order_relaxed);
            }
            processed_count_.fetch_add(1, std::memory_order_relaxed);

            if (local_batch.size() >= 64) {
                std::lock_guard<std::mutex> lock(results_mutex);
                for (auto& r : local_batch) {
                    parsed_records.push_back(std::move(r));
                }
                local_batch.clear();
            }
        }

        if (!local_batch.empty()) {
            std::lock_guard<std::mutex> lock(results_mutex);
            for (auto& r : local_batch) {
                parsed_records.push_back(std::move(r));
            }
        }
    };

    std::vector<std::thread> pool;
    pool.reserve(num_workers);
    for (size_t w = 0; w < num_workers; ++w) {
        pool.emplace_back(worker_fn);
    }
    for (auto& t : pool) {
        if (t.joinable()) t.join();
    }

    // 3. Batch upsert into SQLite WAL database
    if (!parsed_records.empty()) {
        db.upsert_tracks_batch(parsed_records);
    }

    int64_t now = current_unix_sec();
    for (const auto& folder : folders) {
        db.update_folder_scan_time(folder, now);
    }

    return parsed_records.size();
}

void LibraryScanner::start_async_scan(DatabaseManager& db, const std::vector<std::string>& folders) {
    if (scanning_.load(std::memory_order_acquire)) {
        return;
    }
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }

    cancel_requested_.store(false, std::memory_order_release);
    scan_completed_.store(false, std::memory_order_release);
    scanning_.store(true, std::memory_order_release);

    worker_thread_ = std::thread([this, &db, folders]() {
        scan_directories_sync(db, folders);
        scanning_.store(false, std::memory_order_release);
        scan_completed_.store(true, std::memory_order_release);
    });
}

bool LibraryScanner::extract_cover_art_rgba(const std::string& filepath,
                                            int& out_width,
                                            int& out_height,
                                            std::vector<uint8_t>& out_rgba,
                                            std::string* out_art_uri) {
    out_width = 0;
    out_height = 0;
    out_rgba.clear();
    if (out_art_uri) out_art_uri->clear();

    namespace fs = std::filesystem;
    std::error_code ec;
    if (filepath.empty() || !fs::exists(filepath, ec)) {
        return false;
    }

    // 1. Try embedded picture from TagLib 2.0 unified complexProperties("PICTURE")
    TagLib::FileRef fref(filepath.c_str());
    if (!fref.isNull() && fref.tag()) {
        auto pictures = fref.tag()->complexProperties("PICTURE");
        for (const auto& pic_map : pictures) {
            auto it = pic_map.find("data");
            if (it != pic_map.end()) {
                TagLib::ByteVector bv = it->second.toByteVector();
                if (!bv.isEmpty()) {
                    int w = 0, h = 0, comp = 0;
                    unsigned char* pixels = stbi_load_from_memory(
                        reinterpret_cast<const stbi_uc*>(bv.data()),
                        static_cast<int>(bv.size()),
                        &w, &h, &comp, 4);
                    if (pixels) {
                        bool ok = decode_rgba_and_downsample(pixels, w, h, out_width, out_height, out_rgba);
                        stbi_image_free(pixels);
                        if (ok) {
                            if (out_art_uri) {
                                *out_art_uri = cache_embedded_cover_bytes(bv.data(), bv.size());
                            }
                            return true;
                        }
                    }
                }
            }
        }
    }

    // 2. Fallback: look for standard album art filenames in the track's parent directory
    fs::path dir = fs::path(filepath).parent_path();
    static constexpr const char* kCoverNames[] = {
        "cover.jpg", "cover.jpeg", "cover.png",
        "folder.jpg", "folder.jpeg", "folder.png",
        "front.jpg", "front.png", "album.jpg", "album.png",
        "Cover.jpg", "Folder.jpg"
    };
    for (const char* name : kCoverNames) {
        fs::path candidate = dir / name;
        if (fs::exists(candidate, ec) && fs::is_regular_file(candidate, ec)) {
            int w = 0, h = 0, comp = 0;
            unsigned char* pixels = stbi_load(candidate.string().c_str(), &w, &h, &comp, 4);
            if (pixels) {
                bool ok = decode_rgba_and_downsample(pixels, w, h, out_width, out_height, out_rgba);
                stbi_image_free(pixels);
                if (ok) {
                    if (out_art_uri) {
                        fs::path canon_cov = fs::weakly_canonical(candidate, ec);
                        *out_art_uri = std::string("file://") + (ec ? candidate.string() : canon_cov.string());
                    }
                    return true;
                }
            }
        }
    }

    return false;
}

} // namespace xcm
