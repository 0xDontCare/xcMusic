#include "ui/ui_state.hpp"
#include "ui/ui_state_internal.hpp"
#include "audio/audio_engine.hpp"
#include "ui/theme_loader.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>

namespace xcm {

namespace ui_detail {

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

int compare_case_insensitive(const std::string& a, const std::string& b) {
    const size_t min_len = std::min(a.size(), b.size());
    for (size_t i = 0; i < min_len; ++i) {
        int ca = std::tolower(static_cast<unsigned char>(a[i]));
        int cb = std::tolower(static_cast<unsigned char>(b[i]));
        if (ca != cb) return (ca < cb) ? -1 : 1;
    }
    if (a.size() != b.size()) {
        return (a.size() < b.size()) ? -1 : 1;
    }
    return a.compare(b);
}

bool equals_case_insensitive(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::string trim_str(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string lower_strip_key(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (c == ' ' || c == '_' || c == '-' || c == '\t') continue;
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

std::string make_album_group_key(const std::string& album, int year) {
    return album + "\x1f" + std::to_string(year);
}

int compare_optional_float(bool ha, float a, bool hb, float b) {
    if (ha != hb) return ha ? -1 : 1;
    if (!ha) return 0;
    if (std::fabs(a - b) < 1e-4f) return 0;
    return (a < b) ? -1 : 1;
}

int compare_tracks_by_col(const UiTrack& a, const UiTrack& b, int col_id) {
    switch (col_id) {
        case COL_TRACK_NUM:
            return (a.track_num < b.track_num) ? -1 : (a.track_num > b.track_num ? 1 : 0);
        case COL_DISC_NUM:
            return (a.disc_num < b.disc_num) ? -1 : (a.disc_num > b.disc_num ? 1 : 0);
        case COL_TITLE:
            return compare_case_insensitive(a.title, b.title);
        case COL_ARTIST:
            return compare_case_insensitive(a.artist, b.artist);
        case COL_ALBUM:
            return compare_case_insensitive(a.album, b.album);
        case COL_GENRE:
            return compare_case_insensitive(a.genre, b.genre);
        case COL_YEAR:
            return (a.year < b.year) ? -1 : (a.year > b.year ? 1 : 0);
        case COL_RATING:
            return (a.rating < b.rating) ? -1 : (a.rating > b.rating ? 1 : 0);
        case COL_BPM:
            if (std::fabs(a.bpm - b.bpm) > 0.05f) {
                return (a.bpm < b.bpm) ? -1 : 1;
            }
            return 0;
        case COL_KEY:
            return (a.camelot_key < b.camelot_key) ? -1 : (a.camelot_key > b.camelot_key ? 1 : 0);
        case COL_BITRATE:
            return (a.bitrate_kbps < b.bitrate_kbps) ? -1 : (a.bitrate_kbps > b.bitrate_kbps ? 1 : 0);
        case COL_PLAY_COUNT:
            return (a.play_count < b.play_count) ? -1 : (a.play_count > b.play_count ? 1 : 0);
        case COL_LENGTH:
            return (a.duration_sec < b.duration_sec) ? -1 : (a.duration_sec > b.duration_sec ? 1 : 0);
        case COL_PLAYED_LAST:
            return (a.last_played_at < b.last_played_at) ? -1 : (a.last_played_at > b.last_played_at ? 1 : 0);
        case COL_FILENAME:
            return compare_case_insensitive(a.filename, b.filename);
        case COL_LAST_UPDATED:
            return (a.last_updated_at < b.last_updated_at) ? -1 : (a.last_updated_at > b.last_updated_at ? 1 : 0);
        case COL_FILE_TIME:
            return (a.mtime < b.mtime) ? -1 : (a.mtime > b.mtime ? 1 : 0);
        case COL_COMMENT:
            return compare_case_insensitive(a.comment, b.comment);
        case COL_FILE_SIZE:
            return (a.file_size_bytes < b.file_size_bytes) ? -1 : (a.file_size_bytes > b.file_size_bytes ? 1 : 0);
        case COL_TYPE:
            return compare_case_insensitive(a.codec_type, b.codec_type);
        case COL_ALBUM_ARTIST:
            return compare_case_insensitive(a.album_artist, b.album_artist);
        case COL_FILE_PATH:
            return compare_case_insensitive(a.filepath, b.filepath);
        case COL_ALBUM_GAIN:
            return compare_optional_float(a.has_album_gain, a.album_gain_db, b.has_album_gain, b.album_gain_db);
        case COL_TRACK_GAIN:
            return compare_optional_float(a.has_track_gain, a.track_gain_db, b.has_track_gain, b.track_gain_db);
        case COL_PUBLISHER:
            return compare_case_insensitive(a.publisher, b.publisher);
        case COL_COMPOSER:
            return compare_case_insensitive(a.composer, b.composer);
        case COL_EXTENSION:
            return compare_case_insensitive(a.extension, b.extension);
        case COL_DATE_ADDED:
            return (a.date_added < b.date_added) ? -1 : (a.date_added > b.date_added ? 1 : 0);
        default:
            return 0;
    }
}

void populate_derived_path_fields(UiTrack& t) {
    const std::filesystem::path p = fs_from_utf8(t.filepath);
    t.filename = fs_to_utf8(p.filename());
    std::string ext = fs_to_utf8(p.extension());
    for (char& c : ext) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    t.extension = std::move(ext);
}

std::string escape_query_quoted(const std::string& val) {
    std::string out;
    out.reserve(val.size() + 4);
    for (char c : val) {
        if (c == '\\' || c == '"') {
            out.push_back('\\');
        }
        out.push_back(c);
    }
    return out;
}

UiTrack make_placeholder_ephemeral_track(const std::string& filepath) {
    UiTrack t;
    t.track_id   = 0;
    t.in_library = false;
    t.filepath   = filepath;
    populate_derived_path_fields(t);
    const std::filesystem::path p = fs_from_utf8(filepath);
    t.title  = fs_to_utf8(p.stem());
    if (t.title.empty()) t.title = t.filename.empty() ? filepath : t.filename;
    t.artist = "(Missing File)";
    t.album  = "";
    return t;
}

UiTrack db_record_to_ui_track(const DbTrackRecord& r, bool in_lib) {
    UiTrack t;
    t.track_id        = r.track_id;
    t.in_library      = in_lib;
    t.filepath        = r.filepath;
    populate_derived_path_fields(t);
    t.title           = r.title;
    t.artist          = r.artist;
    t.album           = r.album;
    t.album_artist    = r.album_artist;
    t.genre           = r.genre;
    t.composer        = r.composer;
    t.publisher       = r.publisher;
    t.comment         = r.comment;
    t.codec_type      = r.codec_type;
    t.year            = r.year;
    t.track_num       = r.track_num;
    t.disc_num        = std::max(1, r.disc_num);
    t.duration_sec    = r.duration_sec;
    t.bitrate_kbps    = r.bitrate_kbps;
    t.sample_rate_hz  = r.sample_rate;
    t.channels        = r.channels;
    t.file_size_bytes = r.file_size;
    t.mtime           = r.mtime;
    t.date_added      = r.date_added;
    t.last_updated_at = r.last_updated_at;
    t.rating          = r.rating;
    t.play_count      = r.play_count;
    t.last_played_at  = r.last_played_at;
    t.has_album_gain  = r.has_album_gain;
    t.album_gain_db   = r.album_gain_db;
    t.has_track_gain  = r.has_track_gain;
    t.track_gain_db   = r.track_gain_db;
    t.tag_bpm         = r.tag_bpm;
    t.mir_bpm         = r.mir_bpm;
    t.bpm             = (r.tag_bpm > 0.0f) ? r.tag_bpm : r.nominal_bpm;
    t.camelot_key     = r.camelot_key;
    t.global_energy   = r.global_energy;
    t.vocal_activity  = r.vocal_activity;
    t.arousal         = r.arousal;
    t.valence         = r.valence;
    t.mir_status      = r.mir_status;
    t.mir_version     = r.mir_version;
    t.num_beats       = r.num_beats;
    t.override_mask   = r.override_mask;
    return t;
}

DbTrackRecord ui_track_to_db_record(const UiTrack& t, int64_t mtime) {
    DbTrackRecord r;
    r.track_id        = t.track_id;
    r.filepath        = t.filepath;
    r.mtime           = (mtime != 0) ? mtime : t.mtime;
    r.file_size       = t.file_size_bytes;
    r.title           = t.title;
    r.artist          = t.artist;
    r.artist_hash     = DatabaseManager::compute_string_hash32(DatabaseManager::normalize_for_hash(t.artist));
    r.album           = t.album;
    r.album_hash      = DatabaseManager::compute_string_hash32(DatabaseManager::normalize_for_hash(t.album));
    r.album_artist    = t.album_artist;
    r.genre           = t.genre;
    r.composer        = t.composer;
    r.publisher       = t.publisher;
    r.comment         = t.comment;
    r.codec_type      = t.codec_type;
    r.year            = t.year;
    r.track_num       = t.track_num;
    r.disc_num        = std::max(1, t.disc_num);
    r.duration_sec    = t.duration_sec;
    r.bitrate_kbps    = t.bitrate_kbps;
    r.sample_rate     = t.sample_rate_hz;
    r.channels        = t.channels;
    r.rating          = t.rating;
    r.play_count      = t.play_count;
    r.last_played_at  = t.last_played_at;
    r.has_album_gain  = t.has_album_gain;
    r.album_gain_db   = t.album_gain_db;
    r.has_track_gain  = t.has_track_gain;
    r.track_gain_db   = t.track_gain_db;
    r.tag_bpm         = t.tag_bpm;
    r.date_added      = t.date_added;
    r.last_updated_at = t.last_updated_at;
    r.override_mask   = t.override_mask;
    r.mir_status      = t.mir_status;
    r.mir_version     = t.mir_version;
    r.mir_bpm         = t.mir_bpm;
    r.nominal_bpm     = t.bpm;
    r.camelot_key     = t.camelot_key;
    r.global_energy   = t.global_energy;
    r.vocal_activity  = t.vocal_activity;
    r.arousal         = t.arousal;
    r.valence         = t.valence;
    r.num_beats       = t.num_beats;
    return r;
}

bool parse_optional_float_field(const char* buf, bool& out_has_value, float& out_value) {
    std::string s = trim_str(buf ? buf : "");
    if (s.empty()) {
        out_has_value = false;
        out_value     = 0.0f;
        return true;
    }
    char* end_ptr = nullptr;
    float v = std::strtof(s.c_str(), &end_ptr);
    if (end_ptr == s.c_str() || !std::isfinite(v)) {
        return false;
    }
    out_has_value = true;
    out_value     = v;
    return true;
}

} // namespace ui_detail

using namespace ui_detail;

UiState::~UiState() {
    stop_background_workers();
}

void UiState::stop_background_workers() {
    lan_service.shutdown();
    async_worker.stop();
    scanner.stop();
    mir_indexer.stop();
    replaygain_scanner.stop();
}

void UiState::set_eq_enabled(bool enabled) {
    eq_enabled = enabled;
    mark_session_dirty();
    if (audio_engine) {
        audio_engine->set_eq_enabled(eq_enabled);
    }
}

void UiState::set_eq_preamp_db(float preamp_db) {
    eq_preamp_db = std::clamp(preamp_db, -12.0f, 12.0f);
    mark_session_dirty();
    if (audio_engine) {
        audio_engine->set_eq_preamp_db(eq_preamp_db);
    }
}

void UiState::set_eq_band_gain(size_t band_idx, float gain_db) {
    if (band_idx >= XCM_EQ_BAND_COUNT) return;
    eq_bands_db[band_idx] = std::clamp(gain_db, -12.0f, 12.0f);
    mark_session_dirty();
    if (audio_engine) {
        audio_engine->set_eq_band_gain(band_idx, eq_bands_db[band_idx]);
    }
}

void UiState::sync_eq_to_audio_engine() {
    if (audio_engine) {
        audio_engine->set_eq_all(eq_enabled, eq_preamp_db, eq_bands_db);
    }
}

void UiState::apply_audio_output_settings() {
    audio_backend_idx = std::clamp(audio_backend_idx, 0, 2);
    buffer_latency_ms = std::clamp(buffer_latency_ms, 4, 40);
    mark_session_dirty();
    if (audio_engine) {
        audio_engine->reconfigure_output(audio_backend_idx, buffer_latency_ms);
    }
}

void UiState::request_cover_art_async(const std::string& filepath) {
    if (filepath.empty()) {
        async_worker.cancel_active_cover();
        cover_art_rgba.clear();
        cover_art_width       = 0;
        cover_art_height      = 0;
        cover_art_orig_width  = 0;
        cover_art_orig_height = 0;
        cover_art_source      = CoverArtSource::None;
        cover_art_source_label.clear();
        cover_art_uri.clear();
        cover_art_dirty       = true;
        return;
    }
    async_worker.enqueue_active_cover(filepath);
}

void UiState::request_editor_art_async(const std::string& filepath) {
    if (filepath.empty()) {
        async_worker.cancel_editor_cover();
        metadata_editor.art_rgba.clear();
        metadata_editor.art_width       = 0;
        metadata_editor.art_height      = 0;
        metadata_editor.art_orig_width  = 0;
        metadata_editor.art_orig_height = 0;
        metadata_editor.art_source      = CoverArtSource::None;
        metadata_editor.art_source_label.clear();
        metadata_editor.art_dirty       = true;
        return;
    }
    async_worker.enqueue_editor_cover(filepath);
}

void UiState::open_album_art_viewer(const UiTrack& track, bool from_editor) {
    if (track.filepath.empty()) return;
    AlbumArtViewerState st{};
    st.open_requested  = true;
    st.is_open         = true;
    st.loading         = true;
    st.from_editor     = from_editor;
    st.filepath        = track.filepath;
    st.title           = track.title;
    st.artist          = track.artist;
    st.album           = track.album;
    st.art_dirty       = true;
    if (from_editor) {
        st.original_width  = metadata_editor.art_orig_width;
        st.original_height = metadata_editor.art_orig_height;
        st.source          = metadata_editor.art_source;
        st.source_label    = metadata_editor.art_source_label;
    } else {
        st.original_width  = cover_art_orig_width;
        st.original_height = cover_art_orig_height;
        st.source          = cover_art_source;
        st.source_label    = cover_art_source_label;
    }
    album_art_viewer = std::move(st);
    async_worker.enqueue_viewer_cover(album_art_viewer.filepath, 1600);
}

void UiState::close_album_art_viewer() {
    async_worker.cancel_viewer_cover();
    album_art_viewer.open_requested    = false;
    album_art_viewer.is_open           = false;
    album_art_viewer.opened_this_frame = false;
    album_art_viewer.loading           = false;
    album_art_viewer.rgba.clear();
    album_art_viewer.width             = 0;
    album_art_viewer.height            = 0;
    album_art_viewer.art_dirty         = true;
}

void UiState::wait_for_async_tasks() {
    async_worker.wait_idle();
    poll_async_tasks();
}

void UiState::poll_async_tasks() {
    // 1. Active track cover art decoded on background thread
    if (auto cov = async_worker.take_active_cover_result(); cov.has_value()) {
        if (cov->ok) {
            cover_art_width        = cov->width;
            cover_art_height       = cov->height;
            cover_art_orig_width   = cov->original_width;
            cover_art_orig_height  = cov->original_height;
            cover_art_source       = cov->source;
            cover_art_source_label = std::move(cov->source_label);
            cover_art_rgba         = std::move(cov->rgba);
            cover_art_uri          = std::move(cov->uri);
        } else {
            cover_art_width        = 0;
            cover_art_height       = 0;
            cover_art_orig_width   = 0;
            cover_art_orig_height  = 0;
            cover_art_source       = CoverArtSource::None;
            cover_art_source_label.clear();
            cover_art_rgba.clear();
            cover_art_uri.clear();
        }
        cover_art_dirty = true;
    }

    // 2. Metadata Editor cover preview decoded on background thread
    if (auto ed_cov = async_worker.take_editor_cover_result(); ed_cov.has_value()) {
        if (ed_cov->ok) {
            metadata_editor.art_width        = ed_cov->width;
            metadata_editor.art_height       = ed_cov->height;
            metadata_editor.art_orig_width   = ed_cov->original_width;
            metadata_editor.art_orig_height  = ed_cov->original_height;
            metadata_editor.art_source       = ed_cov->source;
            metadata_editor.art_source_label = std::move(ed_cov->source_label);
            metadata_editor.art_rgba         = std::move(ed_cov->rgba);
        } else {
            metadata_editor.art_width        = 0;
            metadata_editor.art_height       = 0;
            metadata_editor.art_orig_width   = 0;
            metadata_editor.art_orig_height  = 0;
            metadata_editor.art_source       = CoverArtSource::None;
            metadata_editor.art_source_label.clear();
            metadata_editor.art_rgba.clear();
        }
        metadata_editor.art_dirty = true;
    }

    // 2b. High-resolution Album Art Viewer image decoded on background thread (up to 1600x1600)
    if (auto vw_cov = async_worker.take_viewer_cover_result(); vw_cov.has_value()) {
        album_art_viewer.loading = false;
        if (vw_cov->ok) {
            album_art_viewer.width           = vw_cov->width;
            album_art_viewer.height          = vw_cov->height;
            album_art_viewer.original_width  = vw_cov->original_width;
            album_art_viewer.original_height = vw_cov->original_height;
            album_art_viewer.source          = vw_cov->source;
            album_art_viewer.source_label    = std::move(vw_cov->source_label);
            album_art_viewer.rgba            = std::move(vw_cov->rgba);
        } else {
            album_art_viewer.width           = 0;
            album_art_viewer.height          = 0;
            album_art_viewer.rgba.clear();
        }
        album_art_viewer.art_dirty = true;
    }

    // 3. Standard Queue next-track async preload completion
    if (auto pre = async_worker.take_preload_next_result(); pre.has_value()) {
        preload_inflight_qpos = -1;
        preload_inflight_filepath.clear();
        if (pre->ok && !autodj_enabled) {
            preloaded_next_queue_pos = pre->target_qpos;
            preloaded_next_filepath  = std::move(pre->filepath);
        }
    }

    // 4. AutoDJ background Beam Search planning + Deck B preload completion
    if (auto adj = async_worker.take_autodj_plan_result(); adj.has_value()) {
        autodj_planner.apply_async_plan_result(adj->plan, adj->commit_step, adj->next_prng_state);
        if (!adj->plan.valid) {
            autodj_deck_b_track = -1;
        } else {
            autodj_active_template = adj->plan.command.template_id;
            autodj_deck_b_track    = -1;
            for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
                if (all_tracks[i].in_library && all_tracks[i].track_id == adj->plan.command.incoming_track_id) {
                    autodj_deck_b_track = i;
                    break;
                }
            }
            if (adj->deck_b_loaded && adj->loaded_deck_b_id != 0) {
                autodj_loaded_deck_b_id = adj->loaded_deck_b_id;
            }

            const UiTrack* cur = current_track();
            const bool deck_a_is_current_audio =
                (cur && cur->in_library && cur->track_id == adj->deck_a_tid);
            if (autodj_enabled && audio_engine && deck_a_is_current_audio && adj->deck_b_loaded) {
                if (const PlannerTrackNode* pn_a = autodj_planner.find_node(adj->deck_a_tid)) {
                    audio_engine->set_deck_a_beat_grid(pn_a->nominal_bpm, pn_a->beat_timestamps, pn_a->is_downbeat);
                }
                audio_engine->schedule_autodj_transition(adj->plan.command, false);
                autodj_prefetch_triggered = true;
            }
        }
    }
}

void UiState::init_defaults(AudioEngine* engine_ptr, DatabaseManager* db_ptr) {
    stop_background_workers();
    autodj_planner.reset_session();

    audio_engine = engine_ptr;
    db_manager   = db_ptr;

    eq_enabled   = true;
    eq_auto      = false;
    eq_preset_idx = 0;
    eq_preamp_db = 0.0f;
    for (size_t b = 0; b < XCM_EQ_BAND_COUNT; ++b) {
        eq_bands_db[b] = 0.0f;
    }
    if (audio_engine) {
        const Eq10Params cur_eq = audio_engine->eq_params();
        eq_enabled   = cur_eq.enabled;
        eq_preamp_db = cur_eq.preamp_db;
        for (size_t b = 0; b < XCM_EQ_BAND_COUNT; ++b) {
            eq_bands_db[b] = cur_eq.band_gains_db[b];
        }
    }

    std::string default_music_dir = default_user_music_directory();
    std::error_code ec;
    if (!std::filesystem::exists(fs_from_utf8(default_music_dir), ec)) {
        default_music_dir = fs_to_utf8(std::filesystem::current_path(ec));
    }
    std::snprintf(new_folder_input, sizeof(new_folder_input), "%s", default_music_dir.c_str());

    all_tracks.clear();
    queue_track_indices.clear();
    selected_queue_mask.clear();
    reset_shuffle_history();
    active_queue_pos = 0;
    selected_queue_pos = 0;
    last_clicked_queue_pos = 0;
    has_cached_active_track = false;
    cached_active_track = UiTrack{};
    elapsed_sec = 0.0;
    marquee_scroll_sec = 0.0;
    seek_bar_dragging = false;
    seek_preview_sec = 0.0f;
    playback_status = PlaybackStatus::Stopped;
    selected_playlist_row = 0;
    selected_history_row = 0;
    change_path_modal = ChangePathModalState{};
    album_art_viewer  = AlbumArtViewerState{};
    table_column_mask = kDefaultTrackTableColMask;
    tracks_table_layout = DbTableLayout{};
    tracks_table_layout.visibility_mask = kDefaultTrackTableColMask;
    artists_table_layout = DbTableLayout{};
    artists_table_layout.visibility_mask = kDefaultArtistTableColMask;
    albums_table_layout = DbTableLayout{};
    albums_table_layout.visibility_mask = kDefaultAlbumTableColMask;
    tracks_layout_apply_pending = false;
    artists_layout_apply_pending = false;
    albums_layout_apply_pending = false;
    artist_sort_col = ART_COL_ARTIST;
    artist_sort_ascending = true;
    album_sort_col = ALB_COL_ALBUM;
    album_sort_ascending = true;
    metadata_editor = MetadataEditorState{};
    autodj_enabled = false;
    autodj_transition_active = false;
    autodj_transition_progress = 0.0f;
    autodj_prefetch_triggered = false;
    autodj_deck_a_track = -1;
    autodj_deck_b_track = -1;
    autodj_loaded_deck_b_id = 0;
    ThemeRegistry::instance().ensure_loaded();
    theme_id         = ThemeId::ClassicDark;
    active_theme_key = "classic_dark";
    show_theme_help_modal = false;
    autodj_pool_status = AutoDjPoolStatus{};
    music_square_bias = MusicSquareBias{};
    music_square_replan_pending = false;
    music_square_replan_timer   = 0.0;
    preloaded_next_queue_pos    = -1;
    preloaded_next_filepath.clear();
    preload_inflight_qpos       = -1;
    preload_inflight_filepath.clear();
    pending_shuffle_next_pos    = -1;
    standard_crossfade_sec      = 0.0f;
    autodj_allow_fx_transitions = true;
    autodj_planner.set_music_square_bias(music_square_bias);
    autodj_planner.set_allow_fx_transitions(autodj_allow_fx_transitions);

    vu_rms_left = vu_rms_right = 0.0f;
    vu_peak_left = vu_peak_right = 0.0f;
    vu_peak_hold_left = vu_peak_hold_right = 0.0f;
    vu_peak_hold_timer_l = vu_peak_hold_timer_r = 0.0;
    vu_phase_corr = 0.0f;
    vis_beat_pulse = 0.0f;
    prev_autodj_beat_bar = 255;
    spectrogram_history.assign(static_cast<size_t>(kSpectrogramCols * 64), 0.02f);
    spectrogram_write_col = 0;
    spectrogram_accum_sec = 0.0;
    spectrogram_dirty     = true;
    session_autosave_timer = 0.0;
    session_dirty_          = false;
    queue_dirty_            = false;
    session_persisted_once_ = false;

    if (db_manager) {
        watched_folder_records = db_manager->list_library_folders();
        watched_folders.clear();
        for (const auto& f : watched_folder_records) {
            watched_folders.push_back(f.path);
        }

        // If no watched folders exist yet and ~/Music exists, register it automatically
        if (watched_folders.empty() && std::filesystem::is_directory(fs_from_utf8(default_music_dir), ec)) {
            db_manager->add_library_folder(default_music_dir);
            watched_folder_records = db_manager->list_library_folders();
            for (const auto& f : watched_folder_records) {
                watched_folders.push_back(f.path);
            }
        }

        reload_from_database();

        // Initialize LAN Mesh Federation service (opt-in: stays stopped unless lan_enabled == true in DB)
        lan_service.init(db_manager);
        {
            DbLanNodeConfig lan_cfg = lan_service.get_node_config_snapshot();
            std::snprintf(lan_node_name_input, sizeof(lan_node_name_input), "%s", lan_cfg.display_name.c_str());
            lan_https_port_input = static_cast<int>(lan_cfg.https_port);
        }

        // If library is empty on initial launch and we have watched folders, start background metadata scan.
        // MIR analysis is never forced automatically on startup; users trigger [Analyze MIR] per Mix Pool.
        if (all_tracks.empty() && !watched_folders.empty()) {
            trigger_library_rescan();
        }
    } else {
        watched_folder_records.clear();
        rebuild_library_filters();
    }

    refresh_portable_devices();
    refresh_browser_dir(default_music_dir);

    if (db_manager) {
        load_session_from_db();
    }
    if (audio_engine) {
        audio_engine->set_gapless_enabled(gapless_playback);
        audio_engine->set_standard_crossfade_sec(standard_crossfade_sec);
        sync_eq_to_audio_engine();
        audio_engine->reconfigure_output(audio_backend_idx, buffer_latency_ms);
    }
    sync_active_replaygain();
    snapshot_clean_session_hashes();
}

bool UiState::is_path_in_watched_folders(const std::string& filepath) const {
    if (filepath.empty() || watched_folders.empty()) return false;
    for (const auto& folder : watched_folders) {
        if (path_is_within_directory(filepath, folder)) {
            return true;
        }
    }
    return false;
}

void UiState::reload_from_database() {
    if (!db_manager) {
        rebuild_library_filters();
        return;
    }

    // Preserve currently queued tracks (both tracked by track_id and untracked by filepath) & selection
    struct SavedQueueEntry {
        uint64_t    track_id = 0;
        std::string filepath;
        bool        in_library = true;
        bool        was_selected = false;
        UiTrack     ephemeral_copy{};
    };

    const bool had_active_playing =
        (playback_status == PlaybackStatus::Playing || playback_status == PlaybackStatus::Paused);
    const bool had_cached_before = has_cached_active_track;
    UiTrack active_snapshot{};
    bool has_active_snapshot = false;
    if (had_active_playing && !had_cached_before) {
        if (const UiTrack* cur = current_track()) {
            active_snapshot     = *cur;
            has_active_snapshot = true;
        }
    }

    int prev_active_pos = active_queue_pos;
    int prev_sel_pos    = selected_queue_pos;
    std::vector<SavedQueueEntry> prev_queue;
    prev_queue.reserve(queue_track_indices.size());
    for (size_t qi = 0; qi < queue_track_indices.size(); ++qi) {
        int idx = queue_track_indices[qi];
        if (idx >= 0 && idx < static_cast<int>(all_tracks.size())) {
            SavedQueueEntry e;
            e.track_id     = all_tracks[idx].track_id;
            e.filepath     = all_tracks[idx].filepath;
            e.in_library   = all_tracks[idx].in_library;
            e.was_selected = (qi < selected_queue_mask.size() && selected_queue_mask[qi] != 0);
            if (!e.in_library) e.ephemeral_copy = all_tracks[idx];
            prev_queue.push_back(std::move(e));
        }
    }

    // Reload watched folders (including per-folder Share on LAN opt-in flags)
    watched_folder_records = db_manager->list_library_folders();
    watched_folders.clear();
    for (const auto& f : watched_folder_records) {
        watched_folders.push_back(f.path);
    }

    // Reload tracked library tracks
    auto db_tracks = db_manager->load_all_tracks();
    all_tracks.clear();
    all_tracks.reserve(db_tracks.size());
    std::unordered_map<uint64_t, int> id_to_idx;
    std::unordered_map<std::string, int> path_to_idx;
    id_to_idx.reserve(db_tracks.size());
    path_to_idx.reserve(db_tracks.size());

    for (const auto& r : db_tracks) {
        int idx = static_cast<int>(all_tracks.size());
        id_to_idx[r.track_id] = idx;
        path_to_idx[r.filepath] = idx;
        all_tracks.push_back(db_record_to_ui_track(r, true));
    }

    // Rebuild queue indices mapped to new all_tracks vector (preserving untracked ephemeral items & selection)
    queue_track_indices.clear();
    selected_queue_mask.clear();
    int restored_active_pos = -1;
    int restored_sel_pos    = -1;
    for (size_t qi = 0; qi < prev_queue.size(); ++qi) {
        const auto& e = prev_queue[qi];
        int mapped_idx = -1;
        if (e.track_id != 0) {
            auto it = id_to_idx.find(e.track_id);
            if (it != id_to_idx.end()) mapped_idx = it->second;
        }
        if (mapped_idx < 0 && !e.filepath.empty()) {
            auto pit = path_to_idx.find(e.filepath);
            if (pit != path_to_idx.end()) mapped_idx = pit->second;
        }
        if (mapped_idx < 0 && !e.in_library) {
            mapped_idx = static_cast<int>(all_tracks.size());
            path_to_idx[e.filepath] = mapped_idx;
            all_tracks.push_back(e.ephemeral_copy);
        }
        if (mapped_idx >= 0) {
            int new_qpos = static_cast<int>(queue_track_indices.size());
            if (static_cast<int>(qi) == prev_active_pos) {
                restored_active_pos = new_qpos;
            }
            if (static_cast<int>(qi) == prev_sel_pos) {
                restored_sel_pos = new_qpos;
            }
            queue_track_indices.push_back(mapped_idx);
            selected_queue_mask.push_back(e.was_selected ? 1 : 0);
        }
    }

    if (had_cached_before) {
        if (cached_active_track.track_id != 0) {
            auto it = id_to_idx.find(cached_active_track.track_id);
            if (it != id_to_idx.end()) {
                cached_active_track = all_tracks[it->second];
            } else {
                cached_active_track.in_library = false;
                cached_active_track.track_id   = 0;
            }
        }
        active_queue_pos = -1;
    } else if (restored_active_pos >= 0) {
        active_queue_pos = restored_active_pos;
    } else if (has_active_snapshot) {
        cached_active_track = std::move(active_snapshot);
        if (cached_active_track.track_id != 0 && id_to_idx.find(cached_active_track.track_id) == id_to_idx.end()) {
            cached_active_track.in_library = false;
            cached_active_track.track_id   = 0;
        }
        has_cached_active_track = true;
        active_queue_pos        = -1;
    } else {
        active_queue_pos = 0;
    }

    if (queue_track_indices.empty()) {
        selected_queue_pos     = 0;
        last_clicked_queue_pos = 0;
    } else {
        selected_queue_pos     = (restored_sel_pos >= 0)
                                     ? restored_sel_pos
                                     : std::clamp(selected_queue_pos, 0, static_cast<int>(queue_track_indices.size()) - 1);
        last_clicked_queue_pos = std::clamp(last_clicked_queue_pos, 0, static_cast<int>(queue_track_indices.size()) - 1);
    }
    reset_shuffle_history();

    // Reload playlists & history
    playlists = db_manager->list_playlists();
    if (selected_playlist_idx >= static_cast<int>(playlists.size())) {
        selected_playlist_idx = 0;
    }
    refresh_selected_playlist_tracks();
    history_records = db_manager->load_play_history(200);

    rebuild_library_filters();
    rebuild_autodj_planner_pool();
    if (autodj_pool_status.ready) {
        request_autodj_next_plan_async(false, !autodj_enabled);
    }
    sync_active_replaygain();

    size_t lib_cnt = 0;
    size_t mir_done = 0;
    for (const auto& t : all_tracks) {
        if (!t.in_library) continue;
        lib_cnt++;
        if (t.is_mir_playable()) mir_done++;
    }

    char msg[192];
    if (scanner.files_rejected() > 0) {
        std::snprintf(msg, sizeof(msg), "SQLite WAL Library: %zu tracks (%zu MIR analyzed, %zu skipped), %zu playlists",
                      lib_cnt, mir_done, scanner.files_rejected(), playlists.size());
    } else {
        std::snprintf(msg, sizeof(msg), "SQLite WAL Library: %zu tracks (%zu MIR analyzed), %zu playlists",
                      lib_cnt, mir_done, playlists.size());
    }
    library_status_msg = msg;
}

void UiState::add_watched_folder(const std::string& folder_path, bool trigger_scan) {
    if (folder_path.empty()) return;
    std::error_code ec;
    const std::filesystem::path fp = fs_from_utf8(folder_path);
    std::filesystem::path p = std::filesystem::weakly_canonical(fp, ec);
    const std::filesystem::path& eff = ec ? fp : p;
    std::string canon = fs_to_utf8(eff);

    if (!std::filesystem::is_directory(eff, ec)) {
        library_status_msg = "Folder does not exist: " + canon;
        return;
    }

    if (db_manager) {
        db_manager->add_library_folder(canon);
        watched_folder_records = db_manager->list_library_folders();
    }
    if (std::find(watched_folders.begin(), watched_folders.end(), canon) == watched_folders.end()) {
        watched_folders.push_back(canon);
    }
    if (trigger_scan) {
        trigger_library_rescan();
    }
}

void UiState::remove_watched_folder(const std::string& folder_path) {
    if (db_manager) {
        db_manager->remove_library_folder(folder_path);
        watched_folder_records = db_manager->list_library_folders();
    }
    watched_folders.erase(
        std::remove(watched_folders.begin(), watched_folders.end(), folder_path),
        watched_folders.end()
    );
    if (lan_service.is_enabled()) {
        lan_service.broadcast_discovery_beacon_now();
    }
}

void UiState::set_watched_folder_share_on_lan(const std::string& folder_path, bool share_on_lan) {
    if (db_manager) {
        db_manager->set_library_folder_share_on_lan(folder_path, share_on_lan);
        watched_folder_records = db_manager->list_library_folders();
    } else {
        for (auto& rec : watched_folder_records) {
            if (rec.path == folder_path) {
                rec.share_on_lan = share_on_lan;
                break;
            }
        }
    }
    if (lan_service.is_enabled()) {
        lan_service.broadcast_discovery_beacon_now();
    }
}

bool UiState::is_watched_folder_shared_on_lan(const std::string& folder_path) const {
    for (const auto& rec : watched_folder_records) {
        if (rec.path == folder_path) {
            return rec.share_on_lan;
        }
    }
    return false;
}

void UiState::trigger_library_rescan() {
    if (!db_manager || watched_folders.empty() || scanner.is_scanning()) {
        return;
    }
    library_status_msg = "Scanning watched folders...";
    scanner.start_async_scan(*db_manager, watched_folders);
}

void UiState::prune_library_missing_files() {
    if (!db_manager) return;
    int removed = db_manager->prune_missing_tracks();
    reload_from_database();
    char buf[128];
    std::snprintf(buf, sizeof(buf), "Pruned %d missing track(s) from database.", removed);
    library_status_msg = buf;
}

void UiState::clear_library_database() {
    if (!db_manager) return;
    transport_stop();
    queue_track_indices.clear();
    selected_queue_mask.clear();
    active_queue_pos = 0;
    selected_queue_pos = 0;
    last_clicked_queue_pos = 0;
    mark_queue_dirty();
    reset_shuffle_history();
    db_manager->clear_all_tracks();
    reload_from_database();
    library_status_msg = "Cleared all tracks from SQLite database.";
}

int UiState::remove_tracks_from_library(const std::vector<int>& track_indices) {
    if (!db_manager || track_indices.empty()) return 0;

    std::vector<uint64_t> tids;
    tids.reserve(track_indices.size());
    std::unordered_set<uint64_t> seen;
    for (int tidx : track_indices) {
        if (tidx < 0 || tidx >= static_cast<int>(all_tracks.size())) continue;
        const UiTrack& t = all_tracks[tidx];
        if (t.in_library && t.track_id != 0 && seen.insert(t.track_id).second) {
            tids.push_back(t.track_id);
        }
    }
    if (tids.empty()) return 0;

    int deleted = db_manager->delete_tracks(tids);
    mark_queue_dirty();
    reload_from_database();

    char buf[128];
    std::snprintf(buf, sizeof(buf), "Removed %d track(s) from library database (files kept on disk).", deleted);
    library_status_msg = buf;
    return deleted;
}

void UiState::set_track_rating(int track_idx, int rating) {
    if (track_idx < 0 || track_idx >= static_cast<int>(all_tracks.size())) return;
    if (!all_tracks[track_idx].in_library || all_tracks[track_idx].track_id == 0) return;

    int clamped = std::clamp(rating, 0, 5);
    all_tracks[track_idx].rating = clamped;
    if (has_cached_active_track &&
        cached_active_track.in_library &&
        cached_active_track.track_id == all_tracks[track_idx].track_id) {
        cached_active_track.rating = clamped;
    }
    if (db_manager) {
        db_manager->update_track_rating(all_tracks[track_idx].track_id, clamped);
    }
}

void UiState::set_current_track_rating(int rating) {
    const UiTrack* cur = current_track();
    if (!cur || !cur->in_library || cur->track_id == 0) return;
    int clamped = std::clamp(rating, 0, 5);
    if (has_cached_active_track) {
        cached_active_track.rating = clamped;
        for (auto& t : all_tracks) {
            if (t.in_library && t.track_id == cached_active_track.track_id) {
                t.rating = clamped;
            }
        }
        if (db_manager) {
            db_manager->update_track_rating(cached_active_track.track_id, clamped);
        }
        return;
    }
    if (!queue_track_indices.empty() &&
        active_queue_pos >= 0 &&
        active_queue_pos < static_cast<int>(queue_track_indices.size())) {
        set_track_rating(queue_track_indices[active_queue_pos], clamped);
    }
}

void UiState::add_tracks_to_playlist(int playlist_idx, const std::vector<int>& track_indices) {
    if (!db_manager || playlist_idx < 0 || playlist_idx >= static_cast<int>(playlists.size())) return;
    auto tids = db_manager->load_playlist_tracks(playlists[playlist_idx].playlist_id);
    size_t added = 0;
    for (int tidx : track_indices) {
        if (tidx >= 0 && tidx < static_cast<int>(all_tracks.size()) &&
            all_tracks[tidx].in_library && all_tracks[tidx].track_id != 0) {
            tids.push_back(all_tracks[tidx].track_id);
            added++;
        }
    }
    if (added == 0) return;
    db_manager->save_playlist_tracks(playlists[playlist_idx].playlist_id, tids);
    playlists = db_manager->list_playlists();
    refresh_selected_playlist_tracks();
    library_status_msg = "Added " + std::to_string(added) + " track(s) to playlist '" +
                         playlists[std::min(playlist_idx, static_cast<int>(playlists.size()) - 1)].name + "'.";
}

int UiState::find_track_index_by_id_or_path(uint64_t track_id, const std::string& filepath) const {
    if (track_id != 0) {
        for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
            if (all_tracks[i].in_library && all_tracks[i].track_id == track_id) {
                return i;
            }
        }
    }
    if (!filepath.empty()) {
        for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
            if (all_tracks[i].filepath == filepath) {
                return i;
            }
        }
    }
    return -1;
}

void UiState::create_new_playlist(const std::string& name, bool from_current_queue) {
    if (!db_manager || name.empty()) return;
    int64_t pid = db_manager->create_playlist(name);
    if (pid > 0 && from_current_queue) {
        std::vector<uint64_t> tids;
        tids.reserve(queue_track_indices.size());
        for (int idx : queue_track_indices) {
            if (idx >= 0 && idx < static_cast<int>(all_tracks.size()) &&
                all_tracks[idx].in_library && all_tracks[idx].track_id != 0) {
                tids.push_back(all_tracks[idx].track_id);
            }
        }
        db_manager->save_playlist_tracks(pid, tids);
    }
    playlists = db_manager->list_playlists();
    for (int i = 0; i < static_cast<int>(playlists.size()); ++i) {
        if (playlists[i].playlist_id == pid) {
            selected_playlist_idx = i;
            break;
        }
    }
    refresh_selected_playlist_tracks();
    library_status_msg = "Saved playlist: " + name;
}

void UiState::rename_selected_playlist(const std::string& new_name) {
    if (!db_manager || new_name.empty() || playlists.empty()) return;
    int idx = std::clamp(selected_playlist_idx, 0, static_cast<int>(playlists.size()) - 1);
    db_manager->rename_playlist(playlists[idx].playlist_id, new_name);
    playlists = db_manager->list_playlists();
    refresh_selected_playlist_tracks();
}

void UiState::delete_selected_playlist() {
    if (!db_manager || playlists.empty()) return;
    int idx = std::clamp(selected_playlist_idx, 0, static_cast<int>(playlists.size()) - 1);
    db_manager->delete_playlist(playlists[idx].playlist_id);
    playlists = db_manager->list_playlists();
    if (selected_playlist_idx >= static_cast<int>(playlists.size())) {
        selected_playlist_idx = std::max(0, static_cast<int>(playlists.size()) - 1);
    }
    refresh_selected_playlist_tracks();
}

void UiState::refresh_selected_playlist_tracks() {
    selected_playlist_track_indices.clear();
    if (!db_manager || playlists.empty()) return;
    int idx = std::clamp(selected_playlist_idx, 0, static_cast<int>(playlists.size()) - 1);
    auto tids = db_manager->load_playlist_tracks(playlists[idx].playlist_id);

    std::unordered_map<uint64_t, int> id_map;
    id_map.reserve(all_tracks.size());
    for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
        id_map[all_tracks[i].track_id] = i;
    }
    for (uint64_t tid : tids) {
        auto it = id_map.find(tid);
        if (it != id_map.end()) {
            selected_playlist_track_indices.push_back(it->second);
        }
    }
}

void UiState::load_selected_playlist_to_queue(bool auto_play) {
    refresh_selected_playlist_tracks();
    if (selected_playlist_track_indices.empty()) return;
    queue_track_indices = selected_playlist_track_indices;
    active_queue_pos = 0;
    selected_queue_pos = 0;
    last_clicked_queue_pos = 0;
    selected_queue_mask.assign(queue_track_indices.size(), 0);
    if (!selected_queue_mask.empty()) selected_queue_mask[0] = 1;
    has_cached_active_track = false;
    mark_queue_dirty();
    reset_shuffle_history();
    rebuild_autodj_planner_pool();
    load_active_queue_track(auto_play);
}

void UiState::save_current_queue_to_selected_playlist() {
    if (!db_manager || playlists.empty()) return;
    int idx = std::clamp(selected_playlist_idx, 0, static_cast<int>(playlists.size()) - 1);
    std::vector<uint64_t> tids;
    tids.reserve(queue_track_indices.size());
    for (int tidx : queue_track_indices) {
        if (tidx >= 0 && tidx < static_cast<int>(all_tracks.size()) &&
            all_tracks[tidx].in_library && all_tracks[tidx].track_id != 0) {
            tids.push_back(all_tracks[tidx].track_id);
        }
    }
    db_manager->save_playlist_tracks(playlists[idx].playlist_id, tids);
    playlists = db_manager->list_playlists();
    refresh_selected_playlist_tracks();
    library_status_msg = "Updated playlist '" + playlists[idx].name + "' from queue.";
}

bool UiState::export_queue_to_m3u8(const std::string& m3u_path) {
    if (m3u_path.empty()) return false;
    std::vector<DbTrackRecord> recs;
    recs.reserve(queue_track_indices.size());
    for (int idx : queue_track_indices) {
        if (idx >= 0 && idx < static_cast<int>(all_tracks.size())) {
            recs.push_back(ui_track_to_db_record(all_tracks[idx]));
        }
    }
    bool ok = DatabaseManager::export_m3u8(m3u_path, recs);
    library_status_msg = ok ? ("Exported queue to " + m3u_path) : ("Failed to export " + m3u_path);
    return ok;
}

bool UiState::import_m3u8_to_queue(const std::string& m3u_path, bool auto_play) {
    auto filepaths = DatabaseManager::import_m3u8(m3u_path);
    if (filepaths.empty()) {
        library_status_msg = "No valid tracks found in " + m3u_path;
        return false;
    }

    std::unordered_map<std::string, int> path_map;
    path_map.reserve(all_tracks.size());
    for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
        path_map[all_tracks[i].filepath] = i;
    }

    std::vector<DbTrackRecord> newly_scanned_tracked;
    std::vector<int> new_queue;
    for (const auto& fp : filepaths) {
        auto it = path_map.find(fp);
        if (it != path_map.end()) {
            new_queue.push_back(it->second);
        } else {
            DbTrackRecord rec;
            if (LibraryScanner::scan_single_file(fp, rec)) {
                auto it2 = path_map.find(rec.filepath);
                if (it2 != path_map.end()) {
                    new_queue.push_back(it2->second);
                    continue;
                }
                const bool tracked = is_path_in_watched_folders(rec.filepath);
                if (tracked) {
                    newly_scanned_tracked.push_back(rec);
                } else {
                    rec.track_id = 0;
                }
                int new_idx = static_cast<int>(all_tracks.size());
                all_tracks.push_back(db_record_to_ui_track(rec, tracked));
                path_map[rec.filepath] = new_idx;
                new_queue.push_back(new_idx);
            }
        }
    }

    if (db_manager && !newly_scanned_tracked.empty()) {
        db_manager->upsert_tracks_batch(newly_scanned_tracked);
    }

    if (!new_queue.empty()) {
        queue_track_indices = std::move(new_queue);
        active_queue_pos = 0;
        selected_queue_pos = 0;
        last_clicked_queue_pos = 0;
        selected_queue_mask.assign(queue_track_indices.size(), 0);
        selected_queue_mask[0] = 1;
        has_cached_active_track = false;
        mark_queue_dirty();
        reset_shuffle_history();
        rebuild_library_filters();
        rebuild_autodj_planner_pool();
        load_active_queue_track(auto_play);
        library_status_msg = "Imported " + std::to_string(queue_track_indices.size()) + " tracks from " + m3u_path;
        return true;
    }
    return false;
}

void UiState::refresh_portable_devices() {
    portable_mounts = list_portable_device_roots();
}

void UiState::apply_eq_preset(int preset_idx) {
    eq_preset_idx = std::clamp(preset_idx, 0, 5);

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

    for (size_t b = 0; b < XCM_EQ_BAND_COUNT; ++b) {
        eq_bands_db[b] = kPresets[eq_preset_idx][b];
    }
    mark_session_dirty();
    sync_eq_to_audio_engine();
}

void UiState::select_theme_by_key(const std::string& key) {
    auto& reg = ThemeRegistry::instance();
    reg.ensure_loaded();
    const ThemeDefinition& def = reg.resolve(key, ThemeRegistry::key_to_legacy_enum(key));
    active_theme_key  = def.id;
    theme_id          = ThemeRegistry::key_to_legacy_enum(def.id);
    spectrogram_dirty = true;
    mark_session_dirty();
}

void UiState::tick(double dt_sec) {
    anim_time_sec += dt_sec;
    if (playback_status == PlaybackStatus::Playing) {
        marquee_scroll_sec += dt_sec;
    }

    // Dirty-tracked periodic autosave (only touches SQLite when session or queue actually changed)
    session_autosave_timer += dt_sec;
    if (session_autosave_timer >= 5.0) {
        session_autosave_timer = 0.0;
        save_session_to_db(false);
    }

    // Drain completed background async tasks (cover art, next-track preload, AutoDJ Beam Search)
    poll_async_tasks();

    // Check if background TagLib scanner finished (MIR analysis is triggered explicitly per Mix Pool)
    if (scanner.consume_scan_completed()) {
        reload_from_database();
    }

    // Check if background AutoDJ MIR STFT indexer finished
    if (mir_indexer.consume_indexing_completed()) {
        reload_from_database();
    }

    // Check if standalone ReplayGain 2.0 (EBU R128) scanner finished
    poll_replaygain_scanner();

    // Debounced Music Squares replan (Phase 11 & Phase 14 async offload)
    if (music_square_replan_pending) {
        music_square_replan_timer -= dt_sec;
        if (music_square_replan_timer <= 0.0) {
            music_square_replan_pending = false;
            music_square_replan_timer   = 0.0;
            if (autodj_pool_status.ready && !autodj_transition_active && !autodj_telemetry.transition_active) {
                request_autodj_next_plan_async(false, true);
            }
        }
    }

    if (audio_engine) {
        audio_engine->set_volume_pan(volume_pct, pan_balance);
        audio_engine->set_autodj_enabled(autodj_enabled);
        audio_engine->set_gapless_enabled(gapless_playback);
        audio_engine->set_standard_crossfade_sec(standard_crossfade_sec);

        // 1. Handle seamless Standard Queue promotion (Sample-Accurate Gapless or Equal-Power Crossfade)
        //    BEFORE calling set_playing() to prevent any EOF/state race with the DSP worker.
        if (audio_engine->consume_queue_next_promoted()) {
            const int promoted_qpos = preloaded_next_queue_pos;
            preloaded_next_queue_pos = -1;
            preloaded_next_filepath.clear();
            preload_inflight_qpos = -1;
            preload_inflight_filepath.clear();

            if (promoted_qpos == -2 && has_cached_active_track) {
                elapsed_sec        = audio_engine->playback_pos_sec();
                marquee_scroll_sec = 0.0;
                seek_bar_dragging  = false;
            } else if (promoted_qpos >= 0 && promoted_qpos < static_cast<int>(queue_track_indices.size())) {
                if (shuffle_enabled && queue_track_indices.size() > 1 && repeat_mode != RepeatMode::One) {
                    if (shuffle_history_cursor >= 0 &&
                        shuffle_history_cursor + 1 < static_cast<int>(shuffle_history.size()) &&
                        shuffle_history[shuffle_history_cursor + 1] == promoted_qpos) {
                        shuffle_history_cursor++;
                    } else {
                        record_shuffle_visit(promoted_qpos);
                    }
                    pending_shuffle_next_pos = -1;
                }
                has_cached_active_track = false;
                active_queue_pos        = promoted_qpos;
                select_queue_pos(active_queue_pos, false, false);
                elapsed_sec        = audio_engine->playback_pos_sec();
                marquee_scroll_sec = 0.0;
                seek_bar_dragging  = false;
                mark_session_dirty();

                int tidx = queue_track_indices[active_queue_pos];
                if (tidx >= 0 && tidx < static_cast<int>(all_tracks.size()) && all_tracks[tidx].in_library) {
                    autodj_deck_a_track = tidx;
                }

                AudioStreamInfo sinfo = audio_engine->active_stream_info();
                if (UiTrack* mut_cur = current_track_mut()) {
                    mut_cur->sample_rate_hz = sinfo.sample_rate_hz;
                    mut_cur->channels       = sinfo.channels;
                    mut_cur->bitrate_kbps   = sinfo.bitrate_kbps;
                    if (sinfo.duration_sec > 0.1) {
                        mut_cur->duration_sec = sinfo.duration_sec;
                    }
                }

                if (const UiTrack* promoted = current_track()) {
                    request_cover_art_async(promoted->filepath);
                    if (db_manager && promoted->in_library && promoted->track_id != 0) {
                        db_manager->record_play_history(promoted->track_id, false);
                        if (UiTrack* mut_cur = current_track_mut()) {
                            mut_cur->play_count++;
                            mut_cur->last_played_at = static_cast<int64_t>(std::time(nullptr));
                        }
                        history_records = db_manager->load_play_history(200);
                    }
                    if (promoted->in_library && promoted->track_id != 0 && autodj_pool_status.ready) {
                        request_autodj_next_plan_async(false, true);
                    }
                }
            }
        }

        // 2. Handle automated AutoDJ transition (T1-T4) completion (Deck B -> Deck A)
        if (audio_engine->consume_autodj_transition_completed() &&
            !all_tracks.empty() &&
            autodj_deck_b_track >= 0 &&
            autodj_deck_b_track < static_cast<int>(all_tracks.size())) {
            autodj_deck_a_track        = autodj_deck_b_track;
            autodj_transition_active   = false;
            autodj_transition_progress = 0.0f;
            autodj_prefetch_triggered  = false;
            autodj_loaded_deck_b_id    = 0;

            // Synchronize queue position with promoted track
            int found_qpos = -1;
            for (int q = 0; q < static_cast<int>(queue_track_indices.size()); ++q) {
                if (queue_track_indices[q] == autodj_deck_a_track) {
                    found_qpos = q;
                    break;
                }
            }
            if (found_qpos >= 0) {
                active_queue_pos = found_qpos;
                mark_session_dirty();
            } else {
                queue_track_indices.push_back(autodj_deck_a_track);
                sync_queue_selection_size();
                active_queue_pos = static_cast<int>(queue_track_indices.size()) - 1;
                mark_queue_dirty();
            }
            has_cached_active_track = false;
            select_queue_pos(active_queue_pos, false, false);
            elapsed_sec = audio_engine->playback_pos_sec();
            marquee_scroll_sec = 0.0;

            if (const UiTrack* promoted = current_track()) {
                request_cover_art_async(promoted->filepath);
                if (db_manager && promoted->track_id != 0) {
                    db_manager->record_play_history(promoted->track_id, true);
                    history_records = db_manager->load_play_history(200);
                }
            }

            request_autodj_next_plan_async(true, false);
        }

        // 3. Handle true Deck A EOF (when non-gapless or final track in queue) BEFORE set_playing()
        if (audio_engine->consume_track_finished()) {
            if (has_cached_active_track) {
                if (repeat_mode == RepeatMode::One) {
                    transport_seek(0.0);
                    transport_play();
                } else {
                    transport_stop();
                }
            } else if (autodj_enabled && autodj_pool_status.ready &&
                       autodj_deck_b_track >= 0 &&
                       autodj_deck_b_track < static_cast<int>(all_tracks.size())) {
                autodj_deck_a_track = autodj_deck_b_track;
                int found_qpos = -1;
                for (int q = 0; q < static_cast<int>(queue_track_indices.size()); ++q) {
                    if (queue_track_indices[q] == autodj_deck_a_track) {
                        found_qpos = q;
                        break;
                    }
                }
                if (found_qpos >= 0) {
                    active_queue_pos = found_qpos;
                    mark_session_dirty();
                } else {
                    queue_track_indices.push_back(autodj_deck_a_track);
                    sync_queue_selection_size();
                    active_queue_pos = static_cast<int>(queue_track_indices.size()) - 1;
                    mark_queue_dirty();
                }
                select_queue_pos(active_queue_pos, false, false);
                load_active_queue_track(true);
                request_autodj_next_plan_async(true, false);
            } else if (repeat_mode == RepeatMode::One) {
                transport_seek(0.0);
                transport_play();
            } else {
                transport_next();
            }
        }

        audio_engine->set_playing(playback_status == PlaybackStatus::Playing);
        sync_active_replaygain();

        if (playback_status == PlaybackStatus::Playing) {
            elapsed_sec = audio_engine->playback_pos_sec();

            // Per AutoDJ Spec Section 7: Trigger background Planner & Pre-Fetcher as soon as
            // Deck A passes 50% of its scheduled playback window
            const UiTrack* cur = current_track();
            double window_end = cur ? cur->duration_sec : audio_engine->track_duration_sec();
            if (autodj_planner.last_plan().valid && autodj_planner.last_plan().command.out_cue.timestamp_sec > 1.0) {
                window_end = autodj_planner.last_plan().command.out_cue.timestamp_sec;
            }
            if (autodj_enabled && autodj_pool_status.ready && !autodj_prefetch_triggered &&
                !autodj_transition_active && !autodj_telemetry.transition_active &&
                window_end > 1.0 && elapsed_sec >= 0.5 * window_end) {
                autodj_prefetch_triggered = true;
                request_autodj_next_plan_async(false, false);
            }

            // Standard Queue Continuity (non-AutoDJ): non-blocking background next-track preload
            if (!autodj_enabled) {
                sync_standard_next_track_preload();
            }
        }

        autodj_telemetry = audio_engine->autodj_telemetry();
        if (autodj_telemetry.transition_active) {
            autodj_transition_active   = true;
            autodj_transition_progress = autodj_telemetry.transition_progress;
            autodj_active_template     = autodj_telemetry.active_template;
        } else {
            autodj_transition_active   = false;
            autodj_transition_progress = 0.0f;
        }
    } else {
        const UiTrack* cur = current_track();
        if (playback_status == PlaybackStatus::Playing && cur) {
            elapsed_sec += dt_sec;
            if (elapsed_sec >= cur->duration_sec) {
                if (has_cached_active_track) {
                    if (repeat_mode == RepeatMode::One) {
                        elapsed_sec = 0.0;
                    } else {
                        transport_stop();
                    }
                } else if (repeat_mode == RepeatMode::One) {
                    elapsed_sec = 0.0;
                } else {
                    transport_next();
                }
            }
        }
        if (autodj_enabled && autodj_transition_active &&
            autodj_deck_b_track >= 0 && autodj_deck_b_track < static_cast<int>(all_tracks.size())) {
            autodj_transition_progress += static_cast<float>(dt_sec * 0.08);
            if (autodj_transition_progress >= 1.0f) {
                autodj_transition_progress = 0.0f;
                autodj_transition_active = false;
                autodj_deck_a_track = autodj_deck_b_track;
                compute_autodj_next_plan(true);
            }
        }
    }

    // Update FFT spectrum bars, stereo/mono oscilloscope waveforms & stereo/beat telemetry
    bool updated_from_fft = false;
    if (audio_engine) {
        updated_from_fft = audio_engine->update_visualizer(
            spectrum_bars, spectrum_peaks, scope_samples, vis_smoothing, dt_sec,
            scope_left, scope_right, &vis_telemetry
        );
    }

    if (!updated_from_fft && !audio_engine) {
        const bool is_play = (playback_status == PlaybackStatus::Playing);
        float bass_sum = 0.0f;
        for (int i = 0; i < 64; ++i) {
            float target = 0.02f;
            if (is_play) {
                float freq_norm = static_cast<float>(i) / 63.0f;
                float beat_wave = 0.5f + 0.5f * std::sin(static_cast<float>(anim_time_sec * 8.2) - freq_norm * 2.5f);
                float sub_harm  = 0.5f + 0.5f * std::cos(static_cast<float>(anim_time_sec * 13.7) + i * 0.6f);
                float tilt      = 1.0f - 0.55f * freq_norm;
                target = std::clamp((0.25f + 0.45f * beat_wave * beat_wave + 0.28f * sub_harm) * tilt, 0.04f, 0.98f);
            }
            spectrum_bars[i] = spectrum_bars[i] * vis_smoothing + target * (1.0f - vis_smoothing);
            if (spectrum_bars[i] > spectrum_peaks[i]) {
                spectrum_peaks[i] = spectrum_bars[i];
            } else {
                spectrum_peaks[i] = std::max(0.02f, spectrum_peaks[i] - static_cast<float>(dt_sec * 0.32));
            }
            if (i < 14) bass_sum += spectrum_bars[i];
        }
        double sum_l2 = 0.0, sum_r2 = 0.0, sum_lr = 0.0;
        float pl = 0.0f, pr = 0.0f;
        const float amp = is_play ? 0.55f : 0.0f;
        for (int i = 0; i < 256; ++i) {
            float t  = static_cast<float>(i) / 255.0f;
            float ph = static_cast<float>(anim_time_sec * 9.0) + t * 12.56637f;
            float l  = amp * (0.65f * std::sin(ph) + 0.25f * std::sin(ph * 2.1f + 0.4f));
            float r  = amp * (0.62f * std::sin(ph + 0.35f) + 0.28f * std::cos(ph * 2.1f - 0.2f));
            scope_left[i]    = l;
            scope_right[i]   = r;
            scope_samples[i] = 0.5f * (l + r);
            sum_l2 += l * l;
            sum_r2 += r * r;
            sum_lr += l * r;
            pl = std::max(pl, std::fabs(l));
            pr = std::max(pr, std::fabs(r));
        }
        vis_telemetry.rms_left   = static_cast<float>(std::sqrt(sum_l2 / 256.0));
        vis_telemetry.rms_right  = static_cast<float>(std::sqrt(sum_r2 / 256.0));
        vis_telemetry.peak_left  = pl;
        vis_telemetry.peak_right = pr;
        double denom = std::sqrt(sum_l2 * sum_r2);
        vis_telemetry.phase_correlation = (denom > 1e-8) ? static_cast<float>(std::clamp(sum_lr / denom, -1.0, 1.0)) : 0.0f;
        vis_telemetry.bass_energy = bass_sum / 14.0f;
        vis_telemetry.beat_onset  = is_play ? std::clamp(0.5f + 0.5f * std::sin(static_cast<float>(anim_time_sec * 8.2)), 0.0f, 1.0f) : 0.0f;
    }

    // Smooth Stereo VU / Peak Hold / Phase Correlation & Beat Pulse for Visualization Studio
    const float vu_attack  = 1.0f - std::exp(-static_cast<float>(dt_sec) / 0.025f);
    const float vu_release = 1.0f - std::exp(-static_cast<float>(dt_sec) / 0.160f);
    auto smooth_meter = [&](float cur, float tgt) -> float {
        float k = (tgt > cur) ? vu_attack : vu_release;
        return cur + (tgt - cur) * k;
    };
    vu_rms_left   = smooth_meter(vu_rms_left,   vis_telemetry.rms_left);
    vu_rms_right  = smooth_meter(vu_rms_right,  vis_telemetry.rms_right);
    vu_peak_left  = smooth_meter(vu_peak_left,  vis_telemetry.peak_left);
    vu_peak_right = smooth_meter(vu_peak_right, vis_telemetry.peak_right);

    if (vis_telemetry.peak_left >= vu_peak_hold_left) {
        vu_peak_hold_left    = vis_telemetry.peak_left;
        vu_peak_hold_timer_l = 1.15;
    } else if (vu_peak_hold_timer_l > 0.0) {
        vu_peak_hold_timer_l -= dt_sec;
    } else {
        vu_peak_hold_left = std::max(0.0f, vu_peak_hold_left - static_cast<float>(dt_sec * 0.55));
    }

    if (vis_telemetry.peak_right >= vu_peak_hold_right) {
        vu_peak_hold_right   = vis_telemetry.peak_right;
        vu_peak_hold_timer_r = 1.15;
    } else if (vu_peak_hold_timer_r > 0.0) {
        vu_peak_hold_timer_r -= dt_sec;
    } else {
        vu_peak_hold_right = std::max(0.0f, vu_peak_hold_right - static_cast<float>(dt_sec * 0.55));
    }

    const float corr_k = 1.0f - std::exp(-static_cast<float>(dt_sec) / 0.090f);
    vu_phase_corr += (vis_telemetry.phase_correlation - vu_phase_corr) * corr_k;

    // Beat pulse driven by classical bass-flux onset + optional AutoDJ beat phase
    float beat_trigger = vis_telemetry.beat_onset;
    if (playback_status == PlaybackStatus::Playing && autodj_enabled) {
        const uint8_t beat_bar = autodj_telemetry.beat_in_bar % 4U;
        if (beat_bar != prev_autodj_beat_bar) {
            prev_autodj_beat_bar = beat_bar;
            beat_trigger = std::max(beat_trigger, (beat_bar == 0) ? 1.0f : 0.72f);
        }
    } else {
        prev_autodj_beat_bar = 255;
    }
    if (beat_trigger > vis_beat_pulse) {
        vis_beat_pulse = vis_beat_pulse * 0.25f + beat_trigger * 0.75f;
    } else {
        vis_beat_pulse = std::max(0.0f, vis_beat_pulse - static_cast<float>(dt_sec * 3.2));
    }

    // Push rolling columns into Waterfall Spectrogram buffer (~45 columns/sec while playing)
    if (spectrogram_history.size() != static_cast<size_t>(kSpectrogramCols * 64)) {
        spectrogram_history.assign(static_cast<size_t>(kSpectrogramCols * 64), 0.02f);
        spectrogram_write_col = 0;
    }
    if (playback_status == PlaybackStatus::Playing) {
        spectrogram_accum_sec += dt_sec;
        constexpr double kSpecStepSec = 1.0 / 45.0;
        while (spectrogram_accum_sec >= kSpecStepSec) {
            spectrogram_accum_sec -= kSpecStepSec;
            float* col_dst = &spectrogram_history[static_cast<size_t>(spectrogram_write_col) * 64];
            std::memcpy(col_dst, spectrum_bars, 64 * sizeof(float));
            spectrogram_write_col = (spectrogram_write_col + 1) % kSpectrogramCols;
            spectrogram_dirty     = true;
        }
    }
}

void UiState::refresh_browser_dir(const std::string& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p = fs::canonical(fs_from_utf8(path), ec);
    if (ec) {
        p = fs::weakly_canonical(fs_from_utf8(path), ec);
        if (ec || !fs::is_directory(p, ec)) {
            p = fs::current_path(ec);
        }
    }
    browser_current_dir = fs_to_utf8(p);
    browser_entries.clear();

    if (p.has_parent_path() && p.parent_path() != p) {
        browser_entries.emplace_back("..", true);
    }

    for (const auto& entry : fs::directory_iterator(p, fs::directory_options::skip_permission_denied, ec)) {
        if (ec) break;
        std::string name = fs_to_utf8(entry.path().filename());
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
    if (has_cached_active_track) return &cached_active_track;
    if (queue_track_indices.empty() || all_tracks.empty()) return nullptr;
    if (active_queue_pos < 0 || active_queue_pos >= static_cast<int>(queue_track_indices.size())) return nullptr;
    int track_idx = queue_track_indices[active_queue_pos];
    if (track_idx < 0 || track_idx >= static_cast<int>(all_tracks.size())) return nullptr;
    return &all_tracks[track_idx];
}

UiTrack* UiState::current_track_mut() {
    if (has_cached_active_track) return &cached_active_track;
    if (queue_track_indices.empty() || all_tracks.empty()) return nullptr;
    if (active_queue_pos < 0 || active_queue_pos >= static_cast<int>(queue_track_indices.size())) return nullptr;
    int track_idx = queue_track_indices[active_queue_pos];
    if (track_idx < 0 || track_idx >= static_cast<int>(all_tracks.size())) return nullptr;
    return &all_tracks[track_idx];
}

std::string UiState::format_time(double seconds, bool negative_prefix) {
    int total_sec = static_cast<int>(std::max(0.0, std::floor(seconds)));
    int mins = total_sec / 60;
    int secs = total_sec % 60;
    char buf[32];
    if (mins >= 60) {
        int hrs = mins / 60;
        mins %= 60;
        std::snprintf(buf, sizeof(buf), "%s%d:%02d:%02d", negative_prefix ? "-" : "", hrs, mins, secs);
    } else {
        std::snprintf(buf, sizeof(buf), "%s%02d:%02d", negative_prefix ? "-" : "", mins, secs);
    }
    return std::string(buf);
}

std::string UiState::format_time_mmss(double seconds) {
    int total_sec = static_cast<int>(std::max(0.0, std::floor(seconds)));
    int mins = total_sec / 60;
    int secs = total_sec % 60;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02d:%02d", mins, secs);
    return std::string(buf);
}

std::string UiState::format_file_size(uint64_t bytes) {
    char buf[32];
    if (bytes >= (1024ULL * 1024ULL * 1024ULL)) {
        std::snprintf(buf, sizeof(buf), "%.2f GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= (1024ULL * 1024ULL)) {
        std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    }
    return std::string(buf);
}

std::string UiState::format_timestamp(int64_t unix_sec) {
    if (unix_sec <= 0) return "---";
    std::time_t tt = static_cast<std::time_t>(unix_sec);
    std::tm tm_buf{};
#ifdef _WIN32
    if (localtime_s(&tm_buf, &tt) != 0) return "---";
#else
    if (!localtime_r(&tt, &tm_buf)) return "---";
#endif
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d",
                  tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                  tm_buf.tm_hour, tm_buf.tm_min);
    return std::string(buf);
}

std::string UiState::format_gain_db(bool has_gain, float gain_db) {
    if (!has_gain) return "---";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%+.2f dB", gain_db);
    return std::string(buf);
}

const char* UiState::camelot_key_name(uint8_t key) {
    static const char* kCamelotNames[24] = {
        "1A", "2A", "3A", "4A", "5A", "6A", "7A", "8A", "9A", "10A", "11A", "12A",
        "1B", "2B", "3B", "4B", "5B", "6B", "7B", "8B", "9B", "10B", "11B", "12B"
    };
    return kCamelotNames[key % 24];
}

} // namespace xcm
