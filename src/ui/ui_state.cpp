#include "ui/ui_state.hpp"
#include "audio/audio_engine.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>

#include <fileref.h>
#include <tag.h>

namespace xcm {

namespace {

bool contains_case_insensitive(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return true;
    auto it = std::search(
        haystack.begin(), haystack.end(),
        needle.begin(), needle.end(),
        [](unsigned char ch1, unsigned char ch2) {
            return std::tolower(ch1) == std::tolower(ch2);
        }
    );
    return it != haystack.end();
}

} // namespace

void UiState::init_defaults(xcm_eq10_t* eq_ptr, AudioEngine* engine_ptr) {
    master_eq = eq_ptr;
    audio_engine = engine_ptr;
    if (audio_engine && !master_eq) {
        master_eq = &audio_engine->master_eq();
    }
    watched_folders = {
        "/home/extreme/Music",
        "/mnt/media/Lossless_FLAC"
    };

    all_tracks = {
        {0x91a01ULL, "/home/extreme/Music/Daft_Punk/Discovery/01_One_More_Time.flac",
         "One More Time", "Daft Punk", "Discovery", "French House", 2001, 1, 320.0, 1040, 44100, 2, 41600000ULL, 5, 123.0f, 19, 0.84f, 0.62f},
        {0x91a02ULL, "/home/extreme/Music/Daft_Punk/Discovery/02_Aerodynamic.flac",
         "Aerodynamic", "Daft Punk", "Discovery", "French House", 2001, 2, 212.0, 1015, 44100, 2, 26890000ULL, 5, 123.0f, 8,  0.88f, 0.05f},
        {0x91a03ULL, "/home/extreme/Music/Daft_Punk/Discovery/03_Digital_Love.flac",
         "Digital Love", "Daft Punk", "Discovery", "French House", 2001, 3, 301.0, 995,  44100, 2, 37400000ULL, 5, 124.7f, 20, 0.76f, 0.58f},
        {0x91a04ULL, "/home/extreme/Music/Daft_Punk/Discovery/04_Harder_Better_Faster.flac",
         "Harder, Better, Faster, Stronger", "Daft Punk", "Discovery", "French House", 2001, 4, 224.0, 1020, 44100, 2, 28560000ULL, 5, 123.5f, 10, 0.82f, 0.70f},
        {0x91a05ULL, "/home/extreme/Music/Daft_Punk/Random_Access_Memories/01_Give_Life_Back.flac",
         "Give Life Back to Music", "Daft Punk", "Random Access Memories", "Nu-Disco", 2013, 1, 275.0, 1120, 88200, 2, 38500000ULL, 4, 118.0f, 9, 0.74f, 0.35f},
        {0x91a06ULL, "/home/extreme/Music/Daft_Punk/Random_Access_Memories/08_Get_Lucky.flac",
         "Get Lucky", "Daft Punk", "Random Access Memories", "Nu-Disco", 2013, 8, 369.0, 1105, 88200, 2, 50960000ULL, 5, 116.0f, 9, 0.79f, 0.68f},

        {0x91b01ULL, "/home/extreme/Music/Justice/Cross/01_Genesis.flac",
         "Genesis", "Justice", "Cross", "Electro House", 2007, 1, 234.0, 1080, 44100, 2, 31590000ULL, 5, 117.5f, 5, 0.92f, 0.04f},
        {0x91b02ULL, "/home/extreme/Music/Justice/Cross/03_DANCE.flac",
         "D.A.N.C.E.", "Justice", "Cross", "Electro House", 2007, 3, 242.0, 1050, 44100, 2, 31760000ULL, 5, 113.0f, 17, 0.85f, 0.74f},
        {0x91b03ULL, "/home/extreme/Music/Justice/Cross/06_Phantom.flac",
         "Phantom", "Justice", "Cross", "Electro House", 2007, 6, 262.0, 1090, 44100, 2, 35690000ULL, 4, 125.0f, 7, 0.90f, 0.08f},

        {0x91c01ULL, "/home/extreme/Music/Kavinsky/OutRun/02_Blizzard.mp3",
         "Blizzard", "Kavinsky", "OutRun", "Synthwave", 2013, 2, 207.0, 320, 44100, 2, 8280000ULL, 4, 122.0f, 7, 0.78f, 0.03f},
        {0x91c02ULL, "/home/extreme/Music/Kavinsky/OutRun/04_Nightcall.mp3",
         "Nightcall", "Kavinsky", "OutRun", "Synthwave", 2013, 4, 258.0, 320, 44100, 2, 10320000ULL, 5, 91.0f, 7, 0.68f, 0.64f},
        {0x91c03ULL, "/home/extreme/Music/Kavinsky/OutRun/06_Testarossa_Autodrive.mp3",
         "Testarossa Autodrive", "Kavinsky", "OutRun", "Synthwave", 2013, 6, 217.0, 320, 44100, 2, 8680000ULL, 4, 126.0f, 8, 0.86f, 0.12f},

        {0x91d01ULL, "/home/extreme/Music/Bicep/Isles/01_Atlas.flac",
         "Atlas", "Bicep", "Isles", "Breakbeat / Electronica", 2021, 1, 352.0, 960, 44100, 2, 42240000ULL, 5, 130.0f, 8, 0.81f, 0.19f},
        {0x91d02ULL, "/home/extreme/Music/Bicep/Isles/03_Apricots.flac",
         "Apricots", "Bicep", "Isles", "Breakbeat / Electronica", 2021, 3, 246.0, 945, 44100, 2, 29050000ULL, 5, 127.0f, 9, 0.77f, 0.31f},
        {0x91d03ULL, "/home/extreme/Music/Bicep/Bicep/02_Glue.flac",
         "Glue", "Bicep", "Bicep", "Breakbeat / UK Garage", 2017, 2, 269.0, 955, 44100, 2, 32110000ULL, 5, 130.0f, 20, 0.80f, 0.15f},

        {0x91e01ULL, "/home/extreme/Music/Röyksopp/Melody_AM/02_Eple.ogg",
         "Eple", "Röyksopp", "Melody A.M.", "Downtempo / Electronic", 2001, 2, 216.0, 256, 44100, 2, 6912000ULL, 5, 121.0f, 6, 0.69f, 0.04f},
        {0x91e02ULL, "/home/extreme/Music/Röyksopp/Melody_AM/05_Poor_Leno.ogg",
         "Poor Leno", "Röyksopp", "Melody A.M.", "Downtempo / Electronic", 2001, 5, 237.0, 256, 44100, 2, 7584000ULL, 4, 122.0f, 7, 0.75f, 0.52f},
        {0x91e03ULL, "/home/extreme/Music/Bonobo/Migration/02_Kerala.opus",
         "Kerala", "Bonobo", "Migration", "Electronica", 2017, 2, 237.0, 192, 48000, 2, 5688000ULL, 5, 125.0f, 8, 0.78f, 0.28f}
    };

    queue_track_indices = {0, 1, 2, 9, 11, 12, 13, 15, 17};
    active_queue_pos = 1; // Currently playing #2 in queue ("Aerodynamic")
    selected_queue_pos = 1;
    elapsed_sec = 165.0; // 02:45

    autodj_deck_a_track = 1;  // Aerodynamic (123 BPM, 9A)
    autodj_deck_b_track = 11; // Testarossa Autodrive (126 BPM, 9A)

    rebuild_library_filters();
    refresh_browser_dir(".");
    load_active_queue_track(true);
    transport_seek(165.0);
}

void UiState::load_active_queue_track(bool auto_play) {
    const UiTrack* cur = current_track();
    if (!cur) {
        playback_status = PlaybackStatus::Stopped;
        elapsed_sec = 0.0;
        if (audio_engine) audio_engine->stop();
        return;
    }

    elapsed_sec = 0.0;
    playback_status = auto_play ? PlaybackStatus::Playing : PlaybackStatus::Paused;
    if (audio_engine) {
        audio_engine->load_track(cur->filepath, cur->bpm, cur->camelot_key, cur->duration_sec, auto_play);
        AudioStreamInfo sinfo = audio_engine->active_stream_info();
        UiTrack* mut_cur = current_track_mut();
        if (mut_cur && !sinfo.is_synth_demo) {
            mut_cur->sample_rate_hz = sinfo.sample_rate_hz;
            mut_cur->channels       = sinfo.channels;
            mut_cur->bitrate_kbps   = sinfo.bitrate_kbps;
            if (sinfo.duration_sec > 0.1) {
                mut_cur->duration_sec = sinfo.duration_sec;
            }
        }
    }
}

void UiState::transport_play() {
    if (queue_track_indices.empty()) return;
    playback_status = PlaybackStatus::Playing;
    if (audio_engine) {
        audio_engine->set_playing(true);
    }
}

void UiState::transport_pause_toggle() {
    if (playback_status == PlaybackStatus::Paused) {
        playback_status = PlaybackStatus::Playing;
        if (audio_engine) audio_engine->set_playing(true);
    } else {
        playback_status = PlaybackStatus::Paused;
        if (audio_engine) audio_engine->set_playing(false);
    }
}

void UiState::transport_stop() {
    playback_status = PlaybackStatus::Stopped;
    elapsed_sec = 0.0;
    if (audio_engine) {
        audio_engine->stop();
    }
}

void UiState::transport_prev() {
    if (queue_track_indices.empty()) return;
    if (elapsed_sec > 4.0) {
        transport_seek(0.0);
        return;
    }
    if (active_queue_pos > 0) {
        active_queue_pos--;
    } else if (repeat_mode == RepeatMode::All) {
        active_queue_pos = static_cast<int>(queue_track_indices.size()) - 1;
    }
    selected_queue_pos = active_queue_pos;
    load_active_queue_track(playback_status == PlaybackStatus::Playing);
}

void UiState::transport_next() {
    if (queue_track_indices.empty()) return;
    if (shuffle_enabled && queue_track_indices.size() > 1) {
        int next_pos = (active_queue_pos + 1 + static_cast<int>(anim_time_sec * 17.0)) %
                       static_cast<int>(queue_track_indices.size());
        if (next_pos == active_queue_pos) {
            next_pos = (active_queue_pos + 1) % static_cast<int>(queue_track_indices.size());
        }
        active_queue_pos = next_pos;
    } else if (active_queue_pos + 1 < static_cast<int>(queue_track_indices.size())) {
        active_queue_pos++;
    } else if (repeat_mode == RepeatMode::All) {
        active_queue_pos = 0;
    } else {
        transport_stop();
        return;
    }
    selected_queue_pos = active_queue_pos;
    load_active_queue_track(playback_status == PlaybackStatus::Playing);
}

void UiState::transport_seek(double sec) {
    const UiTrack* cur = current_track();
    double max_dur = cur ? cur->duration_sec : 240.0;
    elapsed_sec = std::clamp(sec, 0.0, max_dur);
    if (audio_engine) {
        audio_engine->seek(elapsed_sec);
    }
}

void UiState::play_external_file(const std::string& filepath) {
    namespace fs = std::filesystem;
    std::error_code ec;
    std::string stem = fs::path(filepath).stem().string();
    uint64_t fsize = fs::exists(filepath, ec) ? fs::file_size(filepath, ec) : 0ULL;

    UiTrack ext_track;
    ext_track.track_id        = 0x99000ULL + all_tracks.size();
    ext_track.filepath        = filepath;
    ext_track.title           = stem.empty() ? filepath : stem;
    ext_track.artist          = "Local File";
    ext_track.album           = fs::path(filepath).parent_path().filename().string();
    ext_track.genre           = "Audio File";
    ext_track.year            = 2026;
    ext_track.track_num       = static_cast<int>(all_tracks.size() + 1);
    ext_track.duration_sec    = 180.0;
    ext_track.bitrate_kbps    = 320;
    ext_track.sample_rate_hz  = 44100;
    ext_track.channels        = 2;
    ext_track.file_size_bytes = fsize;
    ext_track.rating          = 5;
    ext_track.bpm             = 124.0f;
    ext_track.camelot_key     = 8;

    // Extract UTF-8 metadata via TagLib if the local file exists
    if (!ec && fs::exists(filepath, ec)) {
        TagLib::FileRef fref(filepath.c_str());
        if (!fref.isNull()) {
            if (TagLib::Tag* tag = fref.tag()) {
                std::string t_title  = tag->title().to8Bit(true);
                std::string t_artist = tag->artist().to8Bit(true);
                std::string t_album  = tag->album().to8Bit(true);
                std::string t_genre  = tag->genre().to8Bit(true);
                if (!t_title.empty())  ext_track.title  = t_title;
                if (!t_artist.empty()) ext_track.artist = t_artist;
                if (!t_album.empty())  ext_track.album  = t_album;
                if (!t_genre.empty())  ext_track.genre  = t_genre;
                if (tag->year() > 0)   ext_track.year   = static_cast<int>(tag->year());
                if (tag->track() > 0)  ext_track.track_num = static_cast<int>(tag->track());
            }
            if (TagLib::AudioProperties* props = fref.audioProperties()) {
                if (props->lengthInMilliseconds() > 0) {
                    ext_track.duration_sec = static_cast<double>(props->lengthInMilliseconds()) / 1000.0;
                }
                if (props->bitrate() > 0)    ext_track.bitrate_kbps   = props->bitrate();
                if (props->sampleRate() > 0) ext_track.sample_rate_hz = props->sampleRate();
                if (props->channels() > 0)   ext_track.channels       = props->channels();
            }
        }
    }

    all_tracks.push_back(ext_track);
    int new_idx = static_cast<int>(all_tracks.size()) - 1;
    queue_track_indices.push_back(new_idx);
    active_queue_pos = static_cast<int>(queue_track_indices.size()) - 1;
    selected_queue_pos = active_queue_pos;

    rebuild_library_filters();
    load_active_queue_track(true);
}

void UiState::rebuild_library_filters() {
    std::string q(search_query);

    // 1. Collect matching artists across tracks matching search_query
    std::map<std::string, int> artist_counts;
    int total_search_matches = 0;
    for (const auto& t : all_tracks) {
        bool matches_q = q.empty() ||
                         contains_case_insensitive(t.title, q) ||
                         contains_case_insensitive(t.artist, q) ||
                         contains_case_insensitive(t.album, q) ||
                         contains_case_insensitive(t.genre, q);
        if (matches_q) {
            artist_counts[t.artist]++;
            total_search_matches++;
        }
    }

    artist_filters.clear();
    artist_filters.emplace_back("All Artists", total_search_matches);
    for (const auto& kv : artist_counts) {
        artist_filters.emplace_back(kv.first, kv.second);
    }
    if (selected_artist_idx >= static_cast<int>(artist_filters.size())) {
        selected_artist_idx = 0;
    }

    std::string active_artist = (selected_artist_idx > 0)
                                    ? artist_filters[selected_artist_idx].first
                                    : "";

    // 2. Collect matching albums for selected artist + search_query
    std::map<std::string, int> album_counts;
    int total_artist_matches = 0;
    for (const auto& t : all_tracks) {
        bool matches_q = q.empty() ||
                         contains_case_insensitive(t.title, q) ||
                         contains_case_insensitive(t.artist, q) ||
                         contains_case_insensitive(t.album, q) ||
                         contains_case_insensitive(t.genre, q);
        bool matches_artist = active_artist.empty() || (t.artist == active_artist);
        if (matches_q && matches_artist) {
            std::string album_label = t.album + " (" + std::to_string(t.year) + ")";
            album_counts[album_label]++;
            total_artist_matches++;
        }
    }

    album_filters.clear();
    album_filters.emplace_back("All Albums", total_artist_matches);
    for (const auto& kv : album_counts) {
        album_filters.emplace_back(kv.first, kv.second);
    }
    if (selected_album_idx >= static_cast<int>(album_filters.size())) {
        selected_album_idx = 0;
    }

    std::string active_album_label = (selected_album_idx > 0)
                                         ? album_filters[selected_album_idx].first
                                         : "";

    // 3. Populate filtered_track_indices
    filtered_track_indices.clear();
    for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
        const auto& t = all_tracks[i];
        bool matches_q = q.empty() ||
                         contains_case_insensitive(t.title, q) ||
                         contains_case_insensitive(t.artist, q) ||
                         contains_case_insensitive(t.album, q) ||
                         contains_case_insensitive(t.genre, q);
        bool matches_artist = active_artist.empty() || (t.artist == active_artist);
        std::string album_label = t.album + " (" + std::to_string(t.year) + ")";
        bool matches_album = active_album_label.empty() || (album_label == active_album_label);

        if (matches_q && matches_artist && matches_album) {
            filtered_track_indices.push_back(i);
        }
    }

    if (selected_library_row >= static_cast<int>(filtered_track_indices.size())) {
        selected_library_row = 0;
    }
}

void UiState::apply_eq_preset(int preset_idx) {
    eq_preset_idx = preset_idx;
    if (!master_eq) return;

    static const float kPresets[6][XCM_EQ_BAND_COUNT] = {
        // 0: Flat
        { 0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f},
        // 1: Electronic / Club
        { 4.5f,  4.0f,  1.5f,  0.0f, -1.5f,  1.5f,  1.0f,  2.5f,  4.0f,  4.5f},
        // 2: Rock
        { 4.5f,  3.0f, -2.5f, -3.5f, -1.0f,  2.0f,  4.0f,  5.0f,  5.0f,  5.0f},
        // 3: Bass Boost
        { 6.5f,  5.5f,  4.0f,  1.5f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f},
        // 4: Vocal Presence
        {-2.0f, -1.5f, -1.0f,  1.0f,  3.5f,  4.5f,  4.0f,  2.0f,  0.0f, -1.0f},
        // 5: Classical / Warm
        { 3.0f,  2.0f,  1.0f,  0.0f,  0.0f,  0.0f, -1.0f, -1.5f, -2.0f, -3.0f}
    };

    int idx = std::clamp(preset_idx, 0, 5);
    for (size_t b = 0; b < XCM_EQ_BAND_COUNT; ++b) {
        xcm_eq10_set_band_gain(master_eq, b, kPresets[idx][b]);
    }
}

void UiState::tick(double dt_sec) {
    anim_time_sec += dt_sec;

    if (audio_engine) {
        audio_engine->set_volume_pan(volume_pct, pan_balance);
        audio_engine->set_crossfade(autodj_transition_progress, autodj_enabled && autodj_transition_active);
        audio_engine->set_playing(playback_status == PlaybackStatus::Playing);

        if (playback_status == PlaybackStatus::Playing) {
            elapsed_sec = audio_engine->playback_pos_sec();
        }

        if (audio_engine->consume_track_finished()) {
            if (repeat_mode == RepeatMode::One) {
                transport_seek(0.0);
                transport_play();
            } else {
                transport_next();
            }
        }
    } else {
        const UiTrack* cur = current_track();
        if (playback_status == PlaybackStatus::Playing && cur) {
            elapsed_sec += dt_sec;
            if (elapsed_sec >= cur->duration_sec) {
                if (repeat_mode == RepeatMode::One) {
                    elapsed_sec = 0.0;
                } else {
                    transport_next();
                }
            }
        }
    }

    if (autodj_enabled && autodj_transition_active) {
        autodj_transition_progress += static_cast<float>(dt_sec * 0.08);
        if (autodj_transition_progress >= 1.0f) {
            autodj_transition_progress = 0.0f;
            autodj_transition_active = false;
            autodj_deck_a_track = autodj_deck_b_track;
            autodj_deck_b_track = (autodj_deck_b_track + 1) % static_cast<int>(all_tracks.size());
            autodj_tracks_played_in_arc = (autodj_tracks_played_in_arc + 1) % 10;
            if (audio_engine) {
                const UiTrack& next_b = all_tracks[autodj_deck_b_track];
                audio_engine->load_deck_b(next_b.filepath, next_b.bpm, next_b.camelot_key, next_b.duration_sec);
            }
        }
    }

    // Update FFT spectrum bars & oscilloscope waveform from real AudioEngine DSP stream
    bool updated_from_fft = false;
    if (audio_engine) {
        updated_from_fft = audio_engine->update_visualizer(
            spectrum_bars, spectrum_peaks, scope_samples, vis_smoothing, dt_sec
        );
    }

    if (!updated_from_fft && !audio_engine) {
        for (int i = 0; i < 64; ++i) {
            float target = 0.03f;
            if (playback_status == PlaybackStatus::Playing) {
                float freq_norm = static_cast<float>(i) / 63.0f;
                float beat_pulse = 0.5f + 0.5f * std::sin(static_cast<float>(anim_time_sec * 8.2) - freq_norm * 2.5f);
                float sub_harm   = 0.5f + 0.5f * std::cos(static_cast<float>(anim_time_sec * 13.7) + i * 0.6f);
                float tilt       = 1.0f - 0.55f * freq_norm;
                target = std::clamp((0.25f + 0.45f * beat_pulse * beat_pulse + 0.28f * sub_harm) * tilt, 0.04f, 0.98f);
            }
            spectrum_bars[i] = spectrum_bars[i] * vis_smoothing + target * (1.0f - vis_smoothing);
            if (spectrum_bars[i] > spectrum_peaks[i]) {
                spectrum_peaks[i] = spectrum_bars[i];
            } else {
                spectrum_peaks[i] = std::max(0.02f, spectrum_peaks[i] - static_cast<float>(dt_sec * 0.32));
            }
        }
    }
}

void UiState::refresh_browser_dir(const std::string& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p = fs::canonical(path, ec);
    if (ec) {
        p = fs::current_path(ec);
    }
    browser_current_dir = p.string();
    browser_entries.clear();

    if (p.has_parent_path() && p.parent_path() != p) {
        browser_entries.emplace_back("..", true);
    }

    for (const auto& entry : fs::directory_iterator(p, ec)) {
        if (ec) break;
        std::string name = entry.path().filename().string();
        if (name.empty()) continue;
        bool is_dir = entry.is_directory(ec);
        browser_entries.emplace_back(name, is_dir);
    }

    std::sort(browser_entries.begin(), browser_entries.end(),
              [](const auto& a, const auto& b) {
                  if (a.first == "..") return true;
                  if (b.first == "..") return false;
                  if (a.second != b.second) return a.second > b.second;
                  return a.first < b.first;
              });
    browser_selected_idx = 0;
}

const UiTrack* UiState::current_track() const {
    if (queue_track_indices.empty()) return nullptr;
    int pos = std::clamp(active_queue_pos, 0, static_cast<int>(queue_track_indices.size()) - 1);
    int track_idx = queue_track_indices[pos];
    if (track_idx < 0 || track_idx >= static_cast<int>(all_tracks.size())) return nullptr;
    return &all_tracks[track_idx];
}

UiTrack* UiState::current_track_mut() {
    if (queue_track_indices.empty()) return nullptr;
    int pos = std::clamp(active_queue_pos, 0, static_cast<int>(queue_track_indices.size()) - 1);
    int track_idx = queue_track_indices[pos];
    if (track_idx < 0 || track_idx >= static_cast<int>(all_tracks.size())) return nullptr;
    return &all_tracks[track_idx];
}

std::string UiState::format_time(double seconds, bool negative_prefix) {
    if (seconds < 0.0) seconds = 0.0;
    int total_sec = static_cast<int>(std::round(seconds));
    int hrs = total_sec / 3600;
    int mins = (total_sec % 3600) / 60;
    int secs = total_sec % 60;
    char buf[32];
    if (hrs > 0) {
        std::snprintf(buf, sizeof(buf), "%s%d:%02d:%02d", negative_prefix ? "-" : "", hrs, mins, secs);
    } else {
        std::snprintf(buf, sizeof(buf), "%s%02d:%02d", negative_prefix ? "-" : "", mins, secs);
    }
    return std::string(buf);
}

const char* UiState::camelot_key_name(uint8_t key) {
    static const char* kNames[24] = {
        "1A", "2A", "3A", "4A", "5A", "6A", "7A", "8A", "9A", "10A", "11A", "12A",
        "1B", "2B", "3B", "4B", "5B", "6B", "7B", "8B", "9B", "10B", "11B", "12B"
    };
    return kNames[key % 24];
}

} // namespace xcm
