#include "db/library_scanner.hpp"
#include "audio/decoder.hpp"
#include "platform/platform_fs.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>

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

std::string trim_whitespace(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string first_prop_value(const TagLib::PropertyMap& props, std::initializer_list<const char*> keys) {
    for (const char* k : keys) {
        if (props.contains(k) && !props[k].isEmpty()) {
            std::string val = trim_whitespace(props[k].front().to8Bit(true));
            if (!val.empty()) {
                return val;
            }
        }
    }
    return "";
}

bool parse_replaygain_db(const std::string& raw, float& out_db) {
    std::string s = trim_whitespace(raw);
    if (s.empty()) return false;
    char* end_ptr = nullptr;
    float v = std::strtof(s.c_str(), &end_ptr);
    if (end_ptr == s.c_str() || !std::isfinite(v)) return false;
    if (v < -40.0f || v > 40.0f) return false;
    out_db = v;
    return true;
}

bool parse_r128_gain_db(const std::string& raw, float& out_db) {
    std::string s = trim_whitespace(raw);
    if (s.empty()) return false;
    char* end_ptr = nullptr;
    long q78 = std::strtol(s.c_str(), &end_ptr, 10);
    if (end_ptr == s.c_str()) return false;
    // RFC 7845 Opus R128_*_GAIN is Q7.8 fixed-point dB relative to -23 LUFS;
    // +5.0 dB aligns it with standard ReplayGain (-18 LUFS reference).
    float db = (static_cast<float>(q78) / 256.0f) + 5.0f;
    if (!std::isfinite(db) || db < -40.0f || db > 40.0f) return false;
    out_db = db;
    return true;
}

std::string format_bpm_tag_string(float bpm) {
    char buf[32];
    float rounded_int = std::round(bpm);
    if (std::fabs(bpm - rounded_int) < 0.01f) {
        std::snprintf(buf, sizeof(buf), "%.0f", rounded_int);
    } else {
        std::snprintf(buf, sizeof(buf), "%.2f", bpm);
        // Strip trailing zero after decimal point
        size_t len = std::strlen(buf);
        if (len > 0 && buf[len - 1] == '0') {
            buf[len - 1] = '\0';
        }
    }
    return std::string(buf);
}

void set_or_erase_prop(TagLib::PropertyMap& props, const char* key, const std::string& val) {
    if (val.empty()) {
        props.erase(key);
    } else {
        props.replace(key, TagLib::StringList(TagLib::String(val, TagLib::String::UTF8)));
    }
}

bool decode_rgba_and_downsample(const unsigned char* raw_pixels, int w, int h,
                                int max_dim,
                                int& out_w, int& out_h, std::vector<uint8_t>& out_rgba) {
    if (!raw_pixels || w <= 0 || h <= 0) return false;

    const int limit = (max_dim > 0) ? max_dim : std::max(w, h);
    if (w <= limit && h <= limit) {
        out_w = w;
        out_h = h;
        out_rgba.assign(raw_pixels, raw_pixels + static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
        return true;
    }

    const double scale = static_cast<double>(limit) / static_cast<double>(std::max(w, h));
    out_w = std::max(1, static_cast<int>(std::lround(static_cast<double>(w) * scale)));
    out_h = std::max(1, static_cast<int>(std::lround(static_cast<double>(h) * scale)));
    out_rgba.resize(static_cast<size_t>(out_w) * static_cast<size_t>(out_h) * 4u);

    // High-quality 2D area-averaged resampling (box integration over exact fractional pixel footprint)
    // Eliminates aliasing / moire artifacts when downsampling large artwork to thumbnails or viewer sizes.
    const double step_x = static_cast<double>(w) / static_cast<double>(out_w);
    const double step_y = static_cast<double>(h) / static_cast<double>(out_h);

    for (int dy = 0; dy < out_h; ++dy) {
        const double sy0 = static_cast<double>(dy) * step_y;
        const double sy1 = std::min(static_cast<double>(h), sy0 + step_y);
        const int y_start = std::clamp(static_cast<int>(std::floor(sy0)), 0, h - 1);
        const int y_end   = std::clamp(static_cast<int>(std::ceil(sy1)) - 1, y_start, h - 1);

        for (int dx = 0; dx < out_w; ++dx) {
            const double sx0 = static_cast<double>(dx) * step_x;
            const double sx1 = std::min(static_cast<double>(w), sx0 + step_x);
            const int x_start = std::clamp(static_cast<int>(std::floor(sx0)), 0, w - 1);
            const int x_end   = std::clamp(static_cast<int>(std::ceil(sx1)) - 1, x_start, w - 1);

            double acc_r = 0.0, acc_g = 0.0, acc_b = 0.0, acc_a = 0.0;
            double total_w = 0.0;

            for (int sy = y_start; sy <= y_end; ++sy) {
                const double wy = std::max(0.0, std::min(static_cast<double>(sy + 1), sy1) -
                                                std::max(static_cast<double>(sy), sy0));
                if (wy <= 0.0) continue;
                const unsigned char* row_ptr = raw_pixels + static_cast<size_t>(sy) * static_cast<size_t>(w) * 4u;

                for (int sx = x_start; sx <= x_end; ++sx) {
                    const double wx = std::max(0.0, std::min(static_cast<double>(sx + 1), sx1) -
                                                    std::max(static_cast<double>(sx), sx0));
                    const double wt = wx * wy;
                    if (wt <= 0.0) continue;

                    const unsigned char* src = row_ptr + static_cast<size_t>(sx) * 4u;
                    acc_r += wt * static_cast<double>(src[0]);
                    acc_g += wt * static_cast<double>(src[1]);
                    acc_b += wt * static_cast<double>(src[2]);
                    acc_a += wt * static_cast<double>(src[3]);
                    total_w += wt;
                }
            }

            uint8_t* dst = out_rgba.data() + (static_cast<size_t>(dy) * static_cast<size_t>(out_w) +
                                              static_cast<size_t>(dx)) * 4u;
            if (total_w > 0.0) {
                const double inv = 1.0 / total_w;
                dst[0] = static_cast<uint8_t>(std::clamp<long>(std::lround(acc_r * inv), 0L, 255L));
                dst[1] = static_cast<uint8_t>(std::clamp<long>(std::lround(acc_g * inv), 0L, 255L));
                dst[2] = static_cast<uint8_t>(std::clamp<long>(std::lround(acc_b * inv), 0L, 255L));
                dst[3] = static_cast<uint8_t>(std::clamp<long>(std::lround(acc_a * inv), 0L, 255L));
            } else {
                dst[0] = dst[1] = dst[2] = 0;
                dst[3] = 255;
            }
        }
    }
    return true;
}

TagLib::FileRef open_taglib_fileref(const std::string& utf8_path) {
#ifdef _WIN32
    const std::wstring wpath = utf8_to_wide(utf8_path);
    return wpath.empty() ? TagLib::FileRef() : TagLib::FileRef(wpath.c_str());
#else
    return TagLib::FileRef(utf8_path.c_str());
#endif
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

    const std::filesystem::path out_path = temp_cover_cache_path(ext);
    std::ofstream ofs(out_path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return "";
    ofs.write(data, static_cast<std::streamsize>(len));
    if (!ofs.good()) return "";
    return path_to_file_uri(fs_to_utf8(out_path));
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
    std::string ext = to_lower_ascii(fs_to_utf8(fs_from_utf8(filepath).extension()));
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

int LibraryScanner::parse_camelot_key_tag(const std::string& key_str) {
    if (key_str.empty()) return -1;
    std::string u;
    for (size_t i = 0; i < key_str.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(key_str[i]);
        // Normalize UTF-8 musical sharp (♯ = E2 99 AF) and flat (♭ = E2 99 AD)
        if (ch == 0xE2 && i + 2 < key_str.size() &&
            static_cast<unsigned char>(key_str[i + 1]) == 0x99) {
            const unsigned char b2 = static_cast<unsigned char>(key_str[i + 2]);
            if (b2 == 0xAF) { u.push_back('#'); i += 2; continue; }
            if (b2 == 0xAD) { u.push_back('B'); i += 2; continue; }
        }
        if (!std::isspace(ch)) {
            u.push_back(static_cast<char>(std::toupper(ch)));
        }
    }
    if (u.empty()) return -1;

    // 1. Direct Camelot wheel notation: "1A".."12A" (0..11), "1B".."12B" (12..23)
    if (u.size() >= 2 && (u.back() == 'A' || u.back() == 'B')) {
        bool all_digits = true;
        for (size_t i = 0; i + 1 < u.size(); ++i) {
            if (!std::isdigit(static_cast<unsigned char>(u[i]))) {
                all_digits = false;
                break;
            }
        }
        if (all_digits) {
            int num = std::atoi(u.substr(0, u.size() - 1).c_str());
            if (num >= 1 && num <= 12) {
                return (u.back() == 'B' ? 12 : 0) + (num - 1);
            }
        }
    }

    // 1b. OpenKey notation (Traktor / Mixed In Key): "1m".."12m" (minor), "1d".."12d" (major)
    // OpenKey 1m = Am (8A = 7), 1d = C (8B = 19) => camelot_0based = (openkey_num - 1 + 7) % 12
    if (u.size() >= 2 && (u.back() == 'M' || u.back() == 'D')) {
        bool all_digits = true;
        for (size_t i = 0; i + 1 < u.size(); ++i) {
            if (!std::isdigit(static_cast<unsigned char>(u[i]))) {
                all_digits = false;
                break;
            }
        }
        if (all_digits) {
            int num = std::atoi(u.substr(0, u.size() - 1).c_str());
            if (num >= 1 && num <= 12) {
                const int cam_ring = (num - 1 + 7) % 12;
                return (u.back() == 'D' ? 12 : 0) + cam_ring;
            }
        }
    }

    // 2. Standard musical key notation: e.g. "Am", "C", "F#m", "Bb", "Ebm", "C#min", "Gmaj"
    int pc = -1;
    switch (u[0]) {
        case 'C': pc = 0;  break;
        case 'D': pc = 2;  break;
        case 'E': pc = 4;  break;
        case 'F': pc = 5;  break;
        case 'G': pc = 7;  break;
        case 'A': pc = 9;  break;
        case 'B': pc = 11; break;
        default: return -1;
    }

    size_t pos = 1;
    if (pos < u.size()) {
        if (u[pos] == '#' || u[pos] == 'S') {
            pc = (pc + 1) % 12;
            pos++;
        } else if (u[pos] == 'B') {
            pc = (pc + 11) % 12;
            pos++;
        }
    }

    std::string rest = u.substr(pos);
    bool is_minor = false;
    if (rest.empty() || rest == "MAJ" || rest == "MAJOR" || rest == "M+" || rest == "D") {
        is_minor = false;
    } else if (rest == "M" || rest == "MIN" || rest == "MINOR" || rest == "-") {
        is_minor = true;
    } else {
        return -1;
    }

    // Map pitch class (0=C..11=B) to Camelot index:
    // Minor (0..11 = 1A..12A): Abm(8)->0, Ebm(3)->1, Bbm(10)->2, Fm(5)->3, Cm(0)->4, Gm(7)->5,
    //                          Dm(2)->6, Am(9)->7, Em(4)->8, Bm(11)->9, F#m(6)->10, C#m(1)->11
    // Major (12..23 = 1B..12B): B(11)->12, F#(6)->13, Db(1)->14, Ab(8)->15, Eb(3)->16, Bb(10)->17,
    //                           F(5)->18, C(0)->19, G(7)->20, D(2)->21, A(9)->22, E(4)->23
    static constexpr int kPcToCamelotMinor[12] = {4, 11, 6, 1, 8, 3, 10, 5, 0, 7, 2, 9};
    static constexpr int kPcToCamelotMajor[12] = {19, 14, 21, 16, 23, 18, 13, 20, 15, 22, 17, 12};
    return is_minor ? kPcToCamelotMinor[pc] : kPcToCamelotMajor[pc];
}

std::string LibraryScanner::format_r128_q78_gain(float replaygain_db) {
    // RFC 7845 Opus R128_*_GAIN is signed 16-bit Q7.8 fixed-point dB relative to -23 LUFS.
    // Subtract 5.0 dB to convert from ReplayGain 2.0 (-18 LUFS) to RFC 7845 (-23 LUFS).
    const long q78 = std::clamp<long>(
        std::lround((static_cast<double>(replaygain_db) - 5.0) * 256.0),
        -32768L, 32767L);
    return std::to_string(q78);
}

bool LibraryScanner::parse_r128_q78_gain(const std::string& raw, float& out_replaygain_db) {
    return parse_r128_gain_db(raw, out_replaygain_db);
}

bool LibraryScanner::scan_single_file(const std::string& filepath,
                                      DbTrackRecord& out_rec,
                                      std::string* out_error) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path input_p = fs_from_utf8(filepath);
    if (!fs::exists(input_p, ec) || !fs::is_regular_file(input_p, ec)) {
        if (out_error) *out_error = "File does not exist: " + filepath;
        return false;
    }

    fs::path canon_p = fs::weakly_canonical(input_p, ec);
    const fs::path& eff_p = ec ? input_p : canon_p;
    std::string canon_str = fs_to_utf8(eff_p);

    // Validate magic signature AND actual codec decodability before indexing
    AudioStreamInfo decoded_info{};
    if (!TrackDecoder::is_decodable_audio_file(canon_str, &decoded_info, out_error)) {
        return false;
    }

    uint64_t fsize = fs::file_size(eff_p, ec);
    auto ftime = fs::last_write_time(eff_p, ec);
    int64_t now_ts = current_unix_sec();
    int64_t mtime = ec ? now_ts : file_time_to_unix_sec(ftime);

    out_rec = DbTrackRecord{};
    out_rec.filepath        = canon_str;
    out_rec.mtime           = mtime;
    out_rec.file_size       = fsize;
    out_rec.track_id        = DatabaseManager::compute_track_id(canon_str, mtime);
    out_rec.title           = fs_to_utf8(eff_p.stem());
    out_rec.artist          = "Unknown Artist";
    out_rec.album           = fs_to_utf8(eff_p.parent_path().filename());
    if (out_rec.album.empty()) out_rec.album = "Unknown Album";
    out_rec.genre           = "Unknown";
    out_rec.codec_type      = decoded_info.codec_name;
    out_rec.year            = 0;
    out_rec.track_num       = 0;
    out_rec.disc_num        = 1;
    out_rec.duration_sec    = decoded_info.duration_sec;
    out_rec.bitrate_kbps    = decoded_info.bitrate_kbps;
    out_rec.sample_rate     = decoded_info.sample_rate_hz;
    out_rec.channels        = decoded_info.channels;
    out_rec.rating          = 0;
    out_rec.date_added      = now_ts;
    out_rec.last_updated_at = now_ts;

    // Seed deterministic initial BPM/Key/Energy from track_id until Phase 5 MIR STFT analysis runs
    out_rec.nominal_bpm    = 96.0f + static_cast<float>(out_rec.track_id % 42);
    out_rec.camelot_key    = static_cast<uint8_t>((out_rec.track_id >> 12) % 24);
    out_rec.global_energy  = 0.55f + 0.35f * static_cast<float>((out_rec.track_id >> 20) & 0xFF) / 255.0f;
    out_rec.vocal_activity = 0.15f + 0.55f * static_cast<float>((out_rec.track_id >> 8) & 0xFF) / 255.0f;

    TagLib::FileRef fref = open_taglib_fileref(canon_str);
    if (!fref.isNull()) {
        if (TagLib::Tag* tag = fref.tag()) {
            std::string t_title   = trim_whitespace(tag->title().to8Bit(true));
            std::string t_artist  = trim_whitespace(tag->artist().to8Bit(true));
            std::string t_album   = trim_whitespace(tag->album().to8Bit(true));
            std::string t_genre   = trim_whitespace(tag->genre().to8Bit(true));
            std::string t_comment = trim_whitespace(tag->comment().to8Bit(true));

            if (!t_title.empty())   out_rec.title   = t_title;
            if (!t_artist.empty())  out_rec.artist  = t_artist;
            if (!t_album.empty())   out_rec.album   = t_album;
            if (!t_genre.empty())   out_rec.genre   = t_genre;
            if (!t_comment.empty()) out_rec.comment = t_comment;
            if (tag->year() > 0)    out_rec.year    = static_cast<int>(tag->year());
            if (tag->track() > 0)   out_rec.track_num = static_cast<int>(tag->track());
        }

        // Extract extended metadata from unified TagLib::PropertyMap
        TagLib::PropertyMap props = fref.properties();
        if (props.isEmpty() && fref.tag()) {
            props = fref.tag()->properties();
        }

        if (out_rec.comment.empty()) {
            out_rec.comment = first_prop_value(props, {"COMMENT"});
        }
        out_rec.album_artist = first_prop_value(props, {"ALBUMARTIST", "ALBUM ARTIST", "TPE2"});
        out_rec.composer     = first_prop_value(props, {"COMPOSER", "TCOM"});
        out_rec.publisher    = first_prop_value(props, {"LABEL", "PUBLISHER", "ORGANIZATION", "TPUB"});

        std::string disc_str = first_prop_value(props, {"DISCNUMBER", "DISC", "TPOS"});
        if (!disc_str.empty()) {
            int dval = std::atoi(disc_str.c_str());
            if (dval >= 1 && dval <= 99) {
                out_rec.disc_num = dval;
            }
        }

        // Explicit BPM tag (authoritative over MIR nominal_bpm)
        std::string bpm_str = first_prop_value(props, {"BPM", "TBPM", "TEMPO"});
        if (!bpm_str.empty()) {
            float bpm_val = std::strtof(bpm_str.c_str(), nullptr);
            if (std::isfinite(bpm_val) && bpm_val >= 30.0f && bpm_val <= 300.0f) {
                out_rec.tag_bpm     = bpm_val;
                out_rec.nominal_bpm = bpm_val;
            }
        }

        // Musical / Camelot / OpenKey tag (authoritative over MIR key classification)
        std::string key_str = first_prop_value(props, {"INITIALKEY", "KEY", "TKEY", "TXXX:INITIALKEY", "TXXX:KEY"});
        if (!key_str.empty()) {
            int ck = parse_camelot_key_tag(key_str);
            if (ck >= 0 && ck < 24) {
                out_rec.tag_camelot_key = ck;
                out_rec.camelot_key     = static_cast<uint8_t>(ck);
            }
        }

        // Standard Mood tag (optional continuous calibration hint for Music Squares)
        out_rec.tag_mood = first_prop_value(props, {"MOOD", "TMOO", "TXXX:MOOD"});

        // ReplayGain Track / Album Gains (standard dB tags + RFC 7845 Opus R128 Q7.8 fallback)
        std::string rg_trk = first_prop_value(props, {"REPLAYGAIN_TRACK_GAIN", "TXXX:REPLAYGAIN_TRACK_GAIN"});
        float parsed_db = 0.0f;
        if (!rg_trk.empty() && parse_replaygain_db(rg_trk, parsed_db)) {
            out_rec.has_track_gain = true;
            out_rec.track_gain_db  = parsed_db;
        } else {
            std::string r128_trk = first_prop_value(props, {"R128_TRACK_GAIN"});
            if (!r128_trk.empty() && parse_r128_gain_db(r128_trk, parsed_db)) {
                out_rec.has_track_gain = true;
                out_rec.track_gain_db  = parsed_db;
            }
        }

        std::string rg_alb = first_prop_value(props, {"REPLAYGAIN_ALBUM_GAIN", "TXXX:REPLAYGAIN_ALBUM_GAIN"});
        if (!rg_alb.empty() && parse_replaygain_db(rg_alb, parsed_db)) {
            out_rec.has_album_gain = true;
            out_rec.album_gain_db  = parsed_db;
        } else {
            std::string r128_alb = first_prop_value(props, {"R128_ALBUM_GAIN"});
            if (!r128_alb.empty() && parse_r128_gain_db(r128_alb, parsed_db)) {
                out_rec.has_album_gain = true;
                out_rec.album_gain_db  = parsed_db;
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
    out_rec.recording_key = DatabaseManager::compute_recording_key(
        out_rec.artist, out_rec.album, out_rec.disc_num, out_rec.track_num, out_rec.title);
    out_rec.audio_hash    = DatabaseManager::compute_audio_hash_file(
        out_rec.filepath, out_rec.codec_type, out_rec.duration_sec, out_rec.file_size);

    return true;
}

bool LibraryScanner::write_tags_to_file(const std::string& filepath,
                                        const TrackTagUpdate& update,
                                        std::string* out_error) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path fpath = fs_from_utf8(filepath);
    if (filepath.empty() || !fs::exists(fpath, ec) || !fs::is_regular_file(fpath, ec)) {
        if (out_error) *out_error = "File does not exist or is not a regular file: " + filepath;
        return false;
    }

    // Explicit read-only / write permission check before opening TagLib
    if (!is_file_writable_utf8(filepath)) {
        if (out_error) {
            *out_error = "Cannot write tags (file is read-only or permission denied): " + filepath;
        }
        return false;
    }

    TagLib::FileRef fref = open_taglib_fileref(filepath);
    if (fref.isNull() || !fref.file()) {
        if (out_error) {
            *out_error = "TagLib could not open file for tag writing: " + filepath;
        }
        return false;
    }
    if (fref.file()->readOnly()) {
        if (out_error) {
            *out_error = "Cannot write tags (file opened read-only by TagLib): " + filepath;
        }
        return false;
    }

    TagLib::PropertyMap props = fref.properties();
    const uint32_t m = update.field_mask;

    if (m & OVR_TITLE)        set_or_erase_prop(props, "TITLE", update.title);
    if (m & OVR_ARTIST)       set_or_erase_prop(props, "ARTIST", update.artist);
    if (m & OVR_ALBUM)        set_or_erase_prop(props, "ALBUM", update.album);
    if (m & OVR_ALBUM_ARTIST) {
        props.erase("ALBUM ARTIST");
        set_or_erase_prop(props, "ALBUMARTIST", update.album_artist);
    }
    if (m & OVR_GENRE)        set_or_erase_prop(props, "GENRE", update.genre);
    if (m & OVR_COMPOSER)     set_or_erase_prop(props, "COMPOSER", update.composer);
    if (m & OVR_PUBLISHER) {
        props.erase("PUBLISHER");
        props.erase("ORGANIZATION");
        set_or_erase_prop(props, "LABEL", update.publisher);
    }
    if (m & OVR_COMMENT)      set_or_erase_prop(props, "COMMENT", update.comment);
    if (m & OVR_YEAR) {
        set_or_erase_prop(props, "DATE", (update.year > 0) ? std::to_string(update.year) : "");
    }
    if (m & OVR_TRACK_NUM) {
        set_or_erase_prop(props, "TRACKNUMBER", (update.track_num > 0) ? std::to_string(update.track_num) : "");
    }
    if (m & OVR_DISC_NUM) {
        props.erase("DISC");
        set_or_erase_prop(props, "DISCNUMBER", (update.disc_num > 0) ? std::to_string(update.disc_num) : "");
    }
    if (m & OVR_TAG_BPM) {
        props.erase("TEMPO");
        if (update.tag_bpm > 0.0f) {
            set_or_erase_prop(props, "BPM", format_bpm_tag_string(update.tag_bpm));
        } else {
            props.erase("BPM");
        }
    }
    if (m & OVR_CAMELOT_KEY) {
        props.erase("KEY");
        if (update.has_key_str && !update.key_str.empty()) {
            set_or_erase_prop(props, "INITIALKEY", update.key_str);
        } else {
            props.erase("INITIALKEY");
        }
    }
    const bool is_opus = (TrackDecoder::probe_magic_signature(filepath).format == AudioCodecFormat::OggOpus);
    if (m & OVR_TRACK_GAIN) {
        if (is_opus) {
            props.erase("REPLAYGAIN_TRACK_GAIN");
            props.erase("REPLAYGAIN_TRACK_PEAK");
            if (update.has_track_gain) {
                set_or_erase_prop(props, "R128_TRACK_GAIN", format_r128_q78_gain(update.track_gain_db));
            } else {
                props.erase("R128_TRACK_GAIN");
            }
        } else {
            props.erase("R128_TRACK_GAIN");
            if (update.has_track_gain) {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "%+.2f dB", update.track_gain_db);
                set_or_erase_prop(props, "REPLAYGAIN_TRACK_GAIN", buf);
                if (update.has_track_peak && std::isfinite(update.track_peak) && update.track_peak > 0.0f) {
                    char pbuf[32];
                    std::snprintf(pbuf, sizeof(pbuf), "%.6f", update.track_peak);
                    set_or_erase_prop(props, "REPLAYGAIN_TRACK_PEAK", pbuf);
                }
            } else {
                props.erase("REPLAYGAIN_TRACK_GAIN");
                props.erase("REPLAYGAIN_TRACK_PEAK");
            }
        }
    }
    if (m & OVR_ALBUM_GAIN) {
        if (is_opus) {
            props.erase("REPLAYGAIN_ALBUM_GAIN");
            props.erase("REPLAYGAIN_ALBUM_PEAK");
            if (update.has_album_gain) {
                set_or_erase_prop(props, "R128_ALBUM_GAIN", format_r128_q78_gain(update.album_gain_db));
            } else {
                props.erase("R128_ALBUM_GAIN");
            }
        } else {
            props.erase("R128_ALBUM_GAIN");
            if (update.has_album_gain) {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "%+.2f dB", update.album_gain_db);
                set_or_erase_prop(props, "REPLAYGAIN_ALBUM_GAIN", buf);
                if (update.has_album_peak && std::isfinite(update.album_peak) && update.album_peak > 0.0f) {
                    char pbuf[32];
                    std::snprintf(pbuf, sizeof(pbuf), "%.6f", update.album_peak);
                    set_or_erase_prop(props, "REPLAYGAIN_ALBUM_PEAK", pbuf);
                }
            } else {
                props.erase("REPLAYGAIN_ALBUM_GAIN");
                props.erase("REPLAYGAIN_ALBUM_PEAK");
            }
        }
    }

    fref.setProperties(props);

    // Also update core TagLib::Tag fields for containers with dual tag blocks (e.g. WAV RIFF INFO / ID3v1)
    if (TagLib::Tag* tag = fref.tag()) {
        if (m & OVR_TITLE)     tag->setTitle(TagLib::String(update.title, TagLib::String::UTF8));
        if (m & OVR_ARTIST)    tag->setArtist(TagLib::String(update.artist, TagLib::String::UTF8));
        if (m & OVR_ALBUM)     tag->setAlbum(TagLib::String(update.album, TagLib::String::UTF8));
        if (m & OVR_GENRE)     tag->setGenre(TagLib::String(update.genre, TagLib::String::UTF8));
        if (m & OVR_COMMENT)   tag->setComment(TagLib::String(update.comment, TagLib::String::UTF8));
        if (m & OVR_YEAR)      tag->setYear(static_cast<unsigned int>(std::max(0, update.year)));
        if (m & OVR_TRACK_NUM) tag->setTrack(static_cast<unsigned int>(std::max(0, update.track_num)));
    }

    if (!fref.save()) {
        if (out_error) {
            *out_error = "Failed to save tags to file (read-only permissions or unsupported container): " + filepath;
        }
        return false;
    }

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
        const fs::path folder_p = fs_from_utf8(folder);
        if (!fs::exists(folder_p, ec) || !fs::is_directory(folder_p, ec)) continue;

        auto iter = fs::recursive_directory_iterator(
            folder_p, fs::directory_options::skip_permission_denied, ec);
        for (const auto& entry : iter) {
            if (cancel_requested_.load(std::memory_order_acquire)) break;
            std::error_code file_ec;
            if (!entry.is_regular_file(file_ec)) continue;
            std::string fpath = fs_to_utf8(entry.path());
            std::string ext = to_lower_ascii(fs_to_utf8(entry.path().extension()));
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
    const size_t upserted_count = parsed_records.size();
    if (!parsed_records.empty()) {
        db.upsert_tracks_batch(parsed_records);
        std::vector<DbTrackRecord>().swap(parsed_records);
    }
    std::vector<std::string>().swap(audio_files);

    int64_t now = current_unix_sec();
    for (const auto& folder : folders) {
        db.update_folder_scan_time(folder, now);
    }

    db.release_cache_memory();
    release_unused_process_memory();

    return upserted_count;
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

bool LibraryScanner::extract_cover_art(const std::string& filepath,
                                       int max_dim,
                                       CoverArtDecoded& out,
                                       bool resolve_art_uri) {
    out = CoverArtDecoded{};

    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path fpath = fs_from_utf8(filepath);
    if (filepath.empty() || !fs::exists(fpath, ec)) {
        return false;
    }

    // 1. Try embedded picture from TagLib 2.0 unified complexProperties("PICTURE")
    TagLib::FileRef fref = open_taglib_fileref(filepath);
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
                        bool ok = decode_rgba_and_downsample(pixels, w, h, max_dim, out.width, out.height, out.rgba);
                        stbi_image_free(pixels);
                        if (ok) {
                            out.ok              = true;
                            out.original_width  = w;
                            out.original_height = h;
                            out.source          = CoverArtSource::Embedded;
                            out.source_label    = "Embedded";
                            if (resolve_art_uri) {
                                out.art_uri = cache_embedded_cover_bytes(bv.data(), bv.size());
                            }
                            return true;
                        }
                    }
                }
            }
        }
    }

    // 2. Fallback: look for standard album art filenames in the track's parent directory
    fs::path dir = fpath.parent_path();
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
            unsigned char* pixels = nullptr;
            if (std::FILE* img_fp = fopen_utf8(fs_to_utf8(candidate), "rb")) {
                pixels = stbi_load_from_file(img_fp, &w, &h, &comp, 4);
                std::fclose(img_fp);
            }
            if (pixels) {
                bool ok = decode_rgba_and_downsample(pixels, w, h, max_dim, out.width, out.height, out.rgba);
                stbi_image_free(pixels);
                if (ok) {
                    out.ok              = true;
                    out.original_width  = w;
                    out.original_height = h;
                    out.source          = CoverArtSource::Folder;
                    out.source_label    = std::string("Folder (") + name + ")";
                    if (resolve_art_uri) {
                        fs::path canon_cov = fs::weakly_canonical(candidate, ec);
                        out.art_uri = path_to_file_uri(fs_to_utf8(ec ? candidate : canon_cov));
                    }
                    return true;
                }
            }
        }
    }

    return false;
}

bool LibraryScanner::extract_cover_art_rgba(const std::string& filepath,
                                            int& out_width,
                                            int& out_height,
                                            std::vector<uint8_t>& out_rgba,
                                            std::string* out_art_uri) {
    CoverArtDecoded dec{};
    if (!extract_cover_art(filepath, 256, dec, out_art_uri != nullptr)) {
        out_width = 0;
        out_height = 0;
        out_rgba.clear();
        if (out_art_uri) out_art_uri->clear();
        return false;
    }
    out_width  = dec.width;
    out_height = dec.height;
    out_rgba   = std::move(dec.rgba);
    if (out_art_uri) {
        *out_art_uri = std::move(dec.art_uri);
    }
    return true;
}

bool LibraryScanner::has_cover_art_fast(const std::string& filepath) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path fpath = fs_from_utf8(filepath);
    if (filepath.empty() || !fs::exists(fpath, ec)) return false;

    TagLib::FileRef fref = open_taglib_fileref(filepath);
    if (!fref.isNull() && fref.tag()) {
        auto pictures = fref.tag()->complexProperties("PICTURE");
        for (const auto& pic_map : pictures) {
            auto it = pic_map.find("data");
            if (it != pic_map.end() && !it->second.toByteVector().isEmpty()) {
                return true;
            }
        }
    }

    const fs::path dir = fpath.parent_path();
    static constexpr const char* kCoverNames[] = {
        "cover.jpg", "cover.jpeg", "cover.png",
        "folder.jpg", "folder.jpeg", "folder.png",
        "front.jpg", "front.png", "album.jpg", "album.png",
        "Cover.jpg", "Folder.jpg"
    };
    for (const char* name : kCoverNames) {
        fs::path c = dir / name;
        if (fs::exists(c, ec) && fs::is_regular_file(c, ec)) {
            return true;
        }
    }
    return false;
}

bool LibraryScanner::extract_raw_cover_art_bytes(const std::string& filepath,
                                                 std::vector<uint8_t>& out_bytes,
                                                 std::string& out_mime,
                                                 CoverArtSource& out_source) {
    out_bytes.clear();
    out_mime.clear();
    out_source = CoverArtSource::None;

    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path fpath = fs_from_utf8(filepath);
    if (filepath.empty() || !fs::exists(fpath, ec)) return false;

    auto sniff_image_mime = [](const uint8_t* p, size_t n) -> std::string {
        if (n >= 8 && p[0] == 0x89 && p[1] == 'P' && p[2] == 'N' && p[3] == 'G') return "image/png";
        if (n >= 3 && p[0] == 0xFF && p[1] == 0xD8 && p[2] == 0xFF)             return "image/jpeg";
        if (n >= 4 && p[0] == 'G'  && p[1] == 'I'  && p[2] == 'F')              return "image/gif";
        if (n >= 2 && p[0] == 'B'  && p[1] == 'M')                              return "image/bmp";
        return "application/octet-stream";
    };

    TagLib::FileRef fref = open_taglib_fileref(filepath);
    if (!fref.isNull() && fref.tag()) {
        auto pictures = fref.tag()->complexProperties("PICTURE");
        for (const auto& pic_map : pictures) {
            auto it = pic_map.find("data");
            if (it != pic_map.end()) {
                TagLib::ByteVector bv = it->second.toByteVector();
                if (!bv.isEmpty()) {
                    out_bytes.resize(bv.size());
                    std::memcpy(out_bytes.data(), bv.data(), bv.size());
                    out_mime   = sniff_image_mime(out_bytes.data(), out_bytes.size());
                    out_source = CoverArtSource::Embedded;
                    return true;
                }
            }
        }
    }

    const fs::path dir = fpath.parent_path();
    static constexpr const char* kCoverNames[] = {
        "cover.jpg", "cover.jpeg", "cover.png",
        "folder.jpg", "folder.jpeg", "folder.png",
        "front.jpg", "front.png", "album.jpg", "album.png",
        "Cover.jpg", "Folder.jpg"
    };
    for (const char* name : kCoverNames) {
        fs::path candidate = dir / name;
        if (fs::exists(candidate, ec) && fs::is_regular_file(candidate, ec)) {
            if (std::FILE* fp = fopen_utf8(fs_to_utf8(candidate), "rb")) {
                std::fseek(fp, 0, SEEK_END);
                long sz = std::ftell(fp);
                if (sz > 0 && sz <= 32 * 1024 * 1024L) {
                    std::fseek(fp, 0, SEEK_SET);
                    out_bytes.resize(static_cast<size_t>(sz));
                    if (std::fread(out_bytes.data(), 1, out_bytes.size(), fp) == out_bytes.size()) {
                        std::fclose(fp);
                        out_mime   = sniff_image_mime(out_bytes.data(), out_bytes.size());
                        out_source = CoverArtSource::Folder;
                        return true;
                    }
                    out_bytes.clear();
                }
                std::fclose(fp);
            }
        }
    }
    return false;
}

bool LibraryScanner::decode_cover_art_from_memory(const uint8_t* raw_bytes,
                                                  size_t raw_len,
                                                  int max_dim,
                                                  CoverArtSource source,
                                                  const std::string& source_label,
                                                  CoverArtDecoded& out,
                                                  bool resolve_art_uri) {
    out = CoverArtDecoded{};
    if (!raw_bytes || raw_len == 0 || raw_len > 32u * 1024u * 1024u) {
        return false;
    }

    int w = 0, h = 0, comp = 0;
    unsigned char* pixels = stbi_load_from_memory(
        reinterpret_cast<const stbi_uc*>(raw_bytes),
        static_cast<int>(raw_len),
        &w, &h, &comp, 4);
    if (!pixels) {
        return false;
    }

    bool ok = decode_rgba_and_downsample(pixels, w, h, max_dim, out.width, out.height, out.rgba);
    stbi_image_free(pixels);
    if (!ok) {
        out = CoverArtDecoded{};
        return false;
    }

    out.ok              = true;
    out.original_width  = w;
    out.original_height = h;
    out.source          = source;
    out.source_label    = source_label.empty() ? "LAN Peer" : source_label;
    if (resolve_art_uri) {
        out.art_uri = cache_embedded_cover_bytes(reinterpret_cast<const char*>(raw_bytes), raw_len);
    }
    return true;
}

} // namespace xcm
