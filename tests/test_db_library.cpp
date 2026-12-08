#include "test_helpers.hpp"

#include "audio/audio_engine.hpp"
#include "audio/decoder.hpp"
#include "autodj/indexer.hpp"
#include "autodj/planner.hpp"
#include "core/app_paths.hpp"
#include "db/database.hpp"
#include "db/library_scanner.hpp"
#include "platform/platform_fs.hpp"
#include "ui/ui_state.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <unordered_set>
#include <taglib/fileref.h>
#include <taglib/tag.h>

namespace xcm::test {

int run_suite_db_library() {
    namespace fs = std::filesystem;
    std::error_code ec;
    TempDirGuard tmp("db_library");
    const fs::path& tmp_dir = tmp.path();

    // 1. Phase 3 & 4.5: SQLite3 WAL schema, Multi-Threaded LibraryScanner, TagLib UTF-8, Playlists & .m3u8
    xcm::DatabaseManager db;
    if (!db.open(":memory:")) {
        std::fprintf(stderr, "[FAIL] SQLite3 in-memory database initialization failed.\n");
        return 1;
    }

    const std::string wav1     = (tmp_dir / "01_Test_Track_Alpha.wav").string();
    const std::string wav2     = (tmp_dir / "02_Test_Track_Beta.wav").string();
    const std::string wav3     = (tmp_dir / "03_Test_Track_Gamma.wav").string();
    const std::string fake_mp3 = (tmp_dir / "99_Corrupted_Fake.mp3").string();
    write_test_wav_file(wav1, 44100, 3000, 120.0f, true);
    write_test_wav_file(wav2, 44100, 3200, 124.0f, false);
    write_test_wav_file(wav3, 48000, 3000, 126.0f, true);

    {
        std::ofstream bad_ofs(fake_mp3, std::ios::binary | std::ios::trunc);
        bad_ofs << "NOT_AN_AUDIO_FILE_MAGIC_SIGNATURE_TEST_1234567890";
    }
    if (xcm::TrackDecoder::probe_magic_signature(fake_mp3).format != xcm::AudioCodecFormat::Unknown ||
        xcm::TrackDecoder::probe_magic_signature(wav1).format != xcm::AudioCodecFormat::Wav) {
        std::fprintf(stderr, "[FAIL] Phase 4.5 magic byte signature probing failed.\n");
        return 1;
    }

    {
        TagLib::FileRef f1(wav1.c_str());
        if (!f1.isNull() && f1.tag()) {
            f1.tag()->setTitle(TagLib::String("Čudna šuma (夜の曲)", TagLib::String::UTF8));
            f1.tag()->setArtist(TagLib::String("Кино & Đorđe", TagLib::String::UTF8));
            f1.tag()->setAlbum(TagLib::String("Discovery Phase 3", TagLib::String::UTF8));
            f1.tag()->setGenre(TagLib::String("Electronic", TagLib::String::UTF8));
            f1.tag()->setYear(2026);
            f1.tag()->setTrack(2);
            f1.save();
        }
        TagLib::FileRef f2(wav2.c_str());
        if (!f2.isNull() && f2.tag()) {
            f2.tag()->setTitle(TagLib::String("Aerodynamic", TagLib::String::UTF8));
            f2.tag()->setArtist(TagLib::String("Daft Punk", TagLib::String::UTF8));
            f2.tag()->setAlbum(TagLib::String("Homework", TagLib::String::UTF8));
            f2.tag()->setGenre(TagLib::String("House", TagLib::String::UTF8));
            f2.tag()->setYear(2001);
            f2.tag()->setTrack(1);
            f2.save();
        }
        TagLib::FileRef f3(wav3.c_str());
        if (!f3.isNull() && f3.tag()) {
            f3.tag()->setTitle(TagLib::String("Veridis Quo", TagLib::String::UTF8));
            f3.tag()->setArtist(TagLib::String("Daft Punk", TagLib::String::UTF8));
            f3.tag()->setAlbum(TagLib::String("Homework", TagLib::String::UTF8));
            f3.tag()->setGenre(TagLib::String("House", TagLib::String::UTF8));
            f3.tag()->setYear(2001);
            f3.tag()->setTrack(3);
            f3.save();
        }
    }

    db.add_library_folder(tmp_dir.string());
    xcm::LibraryScanner scanner;
    size_t scanned_count = scanner.scan_directories_sync(db, {tmp_dir.string()});
    auto db_tracks = db.load_all_tracks();
    if (scanned_count != 3 || db_tracks.size() != 3 || scanner.files_rejected() < 1) {
        std::fprintf(stderr, "[FAIL] Phase 3/4.5 LibraryScanner failed (indexed=%zu, rejected=%zu).\n",
                     db_tracks.size(), scanner.files_rejected());
        return 1;
    }

    db.update_track_rating(db_tracks[0].track_id, 5);
    db.record_play_history(db_tracks[0].track_id, false);
    int64_t pl_id = db.create_playlist("Phase 3 Verification Mix");
    db.save_playlist_tracks(pl_id, {db_tracks[0].track_id, db_tracks[1].track_id});
    std::string m3u_file = (tmp_dir / "verify.m3u8").string();
    bool m3u_exported = xcm::DatabaseManager::export_m3u8(m3u_file, db_tracks);
    auto m3u_imported = xcm::DatabaseManager::import_m3u8(m3u_file);
    if (!m3u_exported || m3u_imported.size() != db_tracks.size()) {
        std::fprintf(stderr, "[FAIL] Phase 3 .m3u8 export/import verification failed.\n");
        return 1;
    }

    // Run MIR once so Phase 7 Copy MIR BPM test has mir_bpm populated
    xcm::MirIndexer mir_indexer;
    if (mir_indexer.analyze_pending_sync(db, true) != 3) {
        std::fprintf(stderr, "[FAIL] db_library MIR indexing prerequisite failed.\n");
        return 1;
    }
    std::printf("  [OK] Phase 3 SQLite3 WAL + TagLib Scanner (%zu tracks, 1 playlist, .m3u8 I/O)\n", db_tracks.size());

    // 2. Phase 3 & 4.5 UI State: Multi-Select Filters, Cumulative Sort, Shuffle History, Play/Pause & Session Persistence
    xcm::AudioEngine audio;
    if (!audio.init_dsp_buffers(44100.0f)) return 1;

    xcm::UiState ui;
    ui.init_defaults(&audio, &db);
    ui.apply_eq_preset(1);
    ui.tick(0.016);
    if (ui.all_tracks.size() < 2 || ui.playlists.size() != 1 || ui.history_records.size() != 1) {
        std::fprintf(stderr, "[FAIL] UiState SQLite synchronization failed.\n");
        return 1;
    }

    ui.select_artist_item(1, false, false);
    if (ui.filtered_track_indices.size() != 2) {
        std::fprintf(stderr, "[FAIL] Single artist filter selection failed.\n");
        return 1;
    }
    ui.select_artist_item(2, true, false);
    if (ui.filtered_track_indices.size() != 3 || !ui.is_artist_selected(1) || !ui.is_artist_selected(2)) {
        std::fprintf(stderr, "[FAIL] Ctrl+Click multi-artist filter selection failed.\n");
        return 1;
    }
    ui.select_album_item(1, false, false);
    ui.select_album_item(2, false, true);
    if (ui.filtered_track_indices.size() != 3 || !ui.is_album_selected(1) || !ui.is_album_selected(2)) {
        std::fprintf(stderr, "[FAIL] Shift+Click multi-album filter selection failed.\n");
        return 1;
    }
    ui.reset_library_filter_selections();
    ui.rebuild_library_filters();

    if (ui.all_tracks.size() >= 3) {
        ui.all_tracks[0].disc_num  = 2; ui.all_tracks[0].track_num = 1;
        ui.all_tracks[1].disc_num  = 1; ui.all_tracks[1].track_num = 2;
        ui.all_tracks[2].disc_num  = 1; ui.all_tracks[2].track_num = 1;
        ui.apply_column_sort(xcm::COL_TRACK_NUM, true);
        ui.apply_column_sort(xcm::COL_DISC_NUM, true);
        const auto& r0 = ui.all_tracks[ui.filtered_track_indices[0]];
        const auto& r1 = ui.all_tracks[ui.filtered_track_indices[1]];
        const auto& r2 = ui.all_tracks[ui.filtered_track_indices[2]];
        if (r0.disc_num != 1 || r0.track_num != 1 ||
            r1.disc_num != 1 || r1.track_num != 2 ||
            r2.disc_num != 2 || r2.track_num != 1) {
            std::fprintf(stderr, "[FAIL] Phase 4.5 cumulative stable_sort (Track # then Disc #) failed.\n");
            return 1;
        }
    }

    // Shuffle history
    ui.queue_track_indices = {0, 1, 2};
    ui.active_queue_pos    = 0;
    ui.shuffle_enabled     = true;
    ui.reset_shuffle_history();
    ui.transport_next();
    int second_pos = ui.active_queue_pos;
    ui.transport_next();
    ui.elapsed_sec = 0.0;
    ui.transport_prev();
    if (ui.active_queue_pos != second_pos) {
        std::fprintf(stderr, "[FAIL] Phase 4.5 Shuffle History Prev navigation failed.\n");
        return 1;
    }
    ui.elapsed_sec = 0.0;
    ui.transport_prev();
    if (ui.active_queue_pos != 0) {
        std::fprintf(stderr, "[FAIL] Phase 4.5 Shuffle History initial track restoration failed.\n");
        return 1;
    }

    // Unified Play / Pause toggle
    ui.transport_stop();
    ui.transport_play_pause_toggle();
    if (ui.playback_status != xcm::PlaybackStatus::Playing) return 1;
    ui.transport_play_pause_toggle();
    if (ui.playback_status != xcm::PlaybackStatus::Paused) return 1;
    ui.transport_play_pause_toggle();
    if (ui.playback_status != xcm::PlaybackStatus::Playing) return 1;

    // Session state persistence
    ui.volume_pct = 64.0f;
    ui.pan_balance = -0.25f;
    ui.repeat_mode = xcm::RepeatMode::Off;
    ui.shuffle_enabled = true;
    ui.close_to_tray = true;
    ui.ui_scale_mode = 2;
    ui.audio_backend_idx = 2;
    ui.buffer_latency_ms = 20;
    ui.set_column_visible(xcm::COL_BITRATE, true);
    ui.set_column_visible(xcm::COL_COMPOSER, true);
    ui.set_column_visible(xcm::COL_DATE_ADDED, true);
    uint64_t expected_mask = ui.table_column_mask;
    ui.tracks_table_layout.column_order.resize(xcm::COL_COUNT);
    ui.tracks_table_layout.column_widths.resize(xcm::COL_COUNT, 90.0f);
    for (int c = 0; c < xcm::COL_COUNT; ++c) {
        ui.tracks_table_layout.column_order[c] = static_cast<int16_t>(c);
    }
    std::swap(ui.tracks_table_layout.column_order[xcm::COL_ARTIST],
              ui.tracks_table_layout.column_order[xcm::COL_ALBUM]);
    ui.tracks_table_layout.column_widths[xcm::COL_TITLE] = 275.0f;
    ui.apply_artist_column_sort(xcm::ART_COL_TRACKS, false);
    ui.apply_album_column_sort(xcm::ALB_COL_YEAR, false);
    ui.select_theme_by_key("winamp_retro");
    ui.queue_track_indices = {0, 1};
    ui.active_queue_pos = 1;
    ui.selected_queue_pos = 1;
    ui.elapsed_sec = 0.75;
    ui.save_session_to_db(true);

    xcm::UiState restored_ui;
    restored_ui.init_defaults(&audio, &db);
    if (std::fabs(restored_ui.volume_pct - 64.0f) > 0.01f ||
        std::fabs(restored_ui.pan_balance - (-0.25f)) > 0.01f ||
        restored_ui.repeat_mode != xcm::RepeatMode::Off ||
        !restored_ui.shuffle_enabled ||
        !restored_ui.close_to_tray ||
        restored_ui.ui_scale_mode != 2 ||
        restored_ui.audio_backend_idx != 2 ||
        restored_ui.buffer_latency_ms != 20 ||
        restored_ui.table_column_mask != expected_mask ||
        restored_ui.tracks_table_layout.column_order.size() != xcm::COL_COUNT ||
        restored_ui.tracks_table_layout.column_order[xcm::COL_ARTIST] != xcm::COL_ALBUM ||
        std::fabs(restored_ui.tracks_table_layout.column_widths[xcm::COL_TITLE] - 275.0f) > 0.1f ||
        restored_ui.artist_sort_col != xcm::ART_COL_TRACKS ||
        restored_ui.artist_sort_ascending ||
        restored_ui.album_sort_col != xcm::ALB_COL_YEAR ||
        restored_ui.album_sort_ascending ||
        restored_ui.theme_id != xcm::ThemeId::WinampRetro ||
        restored_ui.queue_track_indices.size() != 2 ||
        restored_ui.active_queue_pos != 1 ||
        std::fabs(restored_ui.elapsed_sec - 0.75) > 0.05) {
        std::fprintf(stderr, "[FAIL] Session state & persistent table layout restoration failed.\n");
        return 1;
    }
    std::printf("  [OK] Phase 3 & 4.5 UI State (Cumulative Sort, Shuffle History, 64-bit Column Layouts)\n");

    // 3. Phase 7: Extended Metadata Engine, DB Overrides, Authoritative BPM, Tag Writer, Batch Edit, RO, Structured Search
    {
        xcm::DatabaseManager legacy_db;
        if (!legacy_db.open(":memory:")) return 1;
        sqlite3_exec(legacy_db.handle(), "DROP TABLE tracks;", nullptr, nullptr, nullptr);
        sqlite3_exec(legacy_db.handle(),
                     "CREATE TABLE tracks ("
                     "track_id INTEGER PRIMARY KEY, filepath TEXT NOT NULL UNIQUE, mtime INTEGER NOT NULL,"
                     "file_size INTEGER NOT NULL DEFAULT 0, title TEXT NOT NULL DEFAULT '',"
                     "artist TEXT NOT NULL DEFAULT '', artist_hash INTEGER NOT NULL DEFAULT 0,"
                     "album TEXT NOT NULL DEFAULT '', album_hash INTEGER NOT NULL DEFAULT 0,"
                     "genre TEXT NOT NULL DEFAULT '', year INTEGER NOT NULL DEFAULT 0,"
                     "track_num INTEGER NOT NULL DEFAULT 0, duration_sec REAL NOT NULL DEFAULT 0.0,"
                     "bitrate_kbps INTEGER NOT NULL DEFAULT 0, sample_rate INTEGER NOT NULL DEFAULT 0,"
                     "channels INTEGER NOT NULL DEFAULT 2, rating INTEGER NOT NULL DEFAULT 0,"
                     "play_count INTEGER NOT NULL DEFAULT 0, last_played_at INTEGER NOT NULL DEFAULT 0);",
                     nullptr, nullptr, nullptr);
        if (!legacy_db.initialize_schema()) {
            std::fprintf(stderr, "[FAIL] Phase 7 ALTER TABLE migration from legacy tracks schema failed.\n");
            return 1;
        }

        xcm::TrackTagUpdate ext_upd{};
        ext_upd.field_mask     = xcm::OVR_ALBUM_ARTIST | xcm::OVR_COMPOSER | xcm::OVR_PUBLISHER |
                                 xcm::OVR_COMMENT | xcm::OVR_DISC_NUM | xcm::OVR_TAG_BPM |
                                 xcm::OVR_CAMELOT_KEY | xcm::OVR_TRACK_GAIN | xcm::OVR_ALBUM_GAIN;
        ext_upd.album_artist   = "Daft Punk (Album Artist)";
        ext_upd.composer       = "Thomas Bangalter";
        ext_upd.publisher      = "Virgin Records";
        ext_upd.comment        = "Phase 7 Extended Metadata Comment";
        ext_upd.disc_num       = 2;
        ext_upd.tag_bpm        = 128.0f;
        ext_upd.has_key_str    = true;
        ext_upd.key_str        = "9A";
        ext_upd.has_track_gain = true;
        ext_upd.track_gain_db  = -6.02f;
        ext_upd.has_album_gain = true;
        ext_upd.album_gain_db  = -5.50f;
        std::string write_err;
        if (!xcm::LibraryScanner::write_tags_to_file(wav2, ext_upd, &write_err)) {
            std::fprintf(stderr, "[FAIL] Phase 7 write_tags_to_file on wav2 failed: %s\n", write_err.c_str());
            return 1;
        }

        int64_t orig_date_added = 0;
        for (const auto& r : db.load_all_tracks()) {
            if (r.filepath == wav2) { orig_date_added = r.date_added; break; }
        }
        scanner.scan_directories_sync(db, {tmp_dir.string()});
        xcm::DbTrackRecord rec_wav2{};
        bool found_wav2 = false;
        for (const auto& r : db.load_all_tracks()) {
            if (r.filepath == wav2) { rec_wav2 = r; found_wav2 = true; break; }
        }
        if (!found_wav2 ||
            rec_wav2.album_artist != "Daft Punk (Album Artist)" ||
            rec_wav2.composer != "Thomas Bangalter" ||
            rec_wav2.publisher != "Virgin Records" ||
            rec_wav2.comment != "Phase 7 Extended Metadata Comment" ||
            rec_wav2.disc_num != 2 ||
            rec_wav2.codec_type != "WAV (PCM/IEEE)" ||
            !rec_wav2.has_track_gain || std::fabs(rec_wav2.track_gain_db - (-6.02f)) > 0.05f ||
            !rec_wav2.has_album_gain || std::fabs(rec_wav2.album_gain_db - (-5.50f)) > 0.05f ||
            std::fabs(rec_wav2.tag_bpm - 128.0f) > 0.05f ||
            std::fabs(rec_wav2.nominal_bpm - 128.0f) > 0.05f ||
            rec_wav2.date_added == 0 || (orig_date_added > 0 && rec_wav2.date_added != orig_date_added) ||
            rec_wav2.last_updated_at == 0) {
            std::fprintf(stderr, "[FAIL] Phase 7 extended PropertyMap extraction / date_added preservation failed.\n");
            return 1;
        }

        xcm::AutoDjPlanner p7_planner;
        p7_planner.rebuild_graph_from_db(db);
        const auto* pn2 = p7_planner.find_node(rec_wav2.track_id);
        if (!pn2 || std::fabs(pn2->nominal_bpm - 128.0f) > 0.05f) {
            std::fprintf(stderr, "[FAIL] Phase 7 authoritative tag_bpm precedence in AutoDjPlanner failed.\n");
            return 1;
        }

        xcm::UiState p7_ui;
        p7_ui.init_defaults(&audio, &db);
        int wav1_idx = -1, wav2_idx = -1;
        for (int i = 0; i < static_cast<int>(p7_ui.all_tracks.size()); ++i) {
            if (p7_ui.all_tracks[i].filepath == wav1) wav1_idx = i;
            if (p7_ui.all_tracks[i].filepath == wav2) wav2_idx = i;
        }
        if (wav1_idx < 0 || wav2_idx < 0) return 1;

        p7_ui.open_metadata_editor_single(wav1_idx);
        p7_ui.metadata_editor_copy_mir_bpm();
        if (p7_ui.metadata_editor.bpm_str[0] == '\0' || !(p7_ui.metadata_editor.dirty_field_mask & xcm::OVR_TAG_BPM)) {
            std::fprintf(stderr, "[FAIL] Phase 7 Copy MIR nominal_bpm to BPM Tag failed.\n");
            return 1;
        }
        std::snprintf(p7_ui.metadata_editor.title, sizeof(p7_ui.metadata_editor.title), "Overridden DB Title");
        p7_ui.metadata_editor.dirty_field_mask |= xcm::OVR_TITLE;
        if (!p7_ui.metadata_editor_apply_save(xcm::MetadataSaveMode::DatabaseOnly)) {
            std::fprintf(stderr, "[FAIL] Phase 7 Save to Database override failed.\n");
            return 1;
        }

        scanner.scan_directories_sync(db, {tmp_dir.string()});
        p7_ui.reload_from_database();
        bool override_survived = false;
        for (const auto& t : p7_ui.all_tracks) {
            if (t.filepath == wav1 && t.title == "Overridden DB Title" && t.tag_bpm > 0.0f && t.override_mask != 0) {
                override_survived = true;
                break;
            }
        }
        if (!override_survived) {
            std::fprintf(stderr, "[FAIL] Phase 7 DB metadata override was lost after folder rescan.\n");
            return 1;
        }

        for (int i = 0; i < static_cast<int>(p7_ui.all_tracks.size()); ++i) {
            if (p7_ui.all_tracks[i].filepath == wav1) wav1_idx = i;
            if (p7_ui.all_tracks[i].filepath == wav2) wav2_idx = i;
        }
        p7_ui.open_metadata_editor_single(wav1_idx);
        p7_ui.metadata_editor_clear_db_overrides();
        if (p7_ui.all_tracks[wav1_idx].title == "Overridden DB Title") {
            std::fprintf(stderr, "[FAIL] Phase 7 Clear DB overrides failed.\n");
            return 1;
        }

        std::string orig_title_a = p7_ui.all_tracks[wav1_idx].title;
        std::string orig_title_b = p7_ui.all_tracks[wav2_idx].title;
        p7_ui.open_metadata_editor({wav1_idx, wav2_idx});
        std::snprintf(p7_ui.metadata_editor.publisher, sizeof(p7_ui.metadata_editor.publisher), "Batch Label 2026");
        p7_ui.metadata_editor.dirty_field_mask |= xcm::OVR_PUBLISHER;
        if (!p7_ui.metadata_editor_apply_save(xcm::MetadataSaveMode::Both) ||
            p7_ui.all_tracks[wav1_idx].publisher != "Batch Label 2026" ||
            p7_ui.all_tracks[wav2_idx].publisher != "Batch Label 2026" ||
            p7_ui.all_tracks[wav1_idx].title != orig_title_a ||
            p7_ui.all_tracks[wav2_idx].title != orig_title_b) {
            std::fprintf(stderr, "[FAIL] Phase 7 batch multi-track Save Both failed.\n");
            return 1;
        }

        p7_ui.open_metadata_editor_single(wav2_idx);
        std::snprintf(p7_ui.metadata_editor.key_str, sizeof(p7_ui.metadata_editor.key_str), "9A");
        p7_ui.metadata_editor.dirty_field_mask |= xcm::OVR_CAMELOT_KEY;
        if (!p7_ui.metadata_editor_apply_save(xcm::MetadataSaveMode::FileOnly) ||
            p7_ui.all_tracks[wav2_idx].camelot_key != 8) {
            std::fprintf(stderr, "[FAIL] Phase 7 Write to File Key (9A) sync failed.\n");
            return 1;
        }

        std::string ro_wav = fs_to_utf8(tmp_dir / "98_ReadOnly.wav");
        write_test_wav_file(ro_wav, 44100, 1500, 120.0f, true);
        fs::permissions(fs_from_utf8(ro_wav),
                        fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write,
                        fs::perm_options::remove, ec);
        xcm::TrackTagUpdate ro_upd{};
        ro_upd.field_mask = xcm::OVR_TITLE;
        ro_upd.title = "Should Fail";
        std::string ro_err;
        bool ro_ok = xcm::LibraryScanner::write_tags_to_file(ro_wav, ro_upd, &ro_err);
        fs::permissions(fs_from_utf8(ro_wav),
                        fs::perms::owner_write,
                        fs::perm_options::add, ec);
        fs::remove(fs_from_utf8(ro_wav), ec);
        if (ro_ok || ro_err.empty()) {
            std::fprintf(stderr, "[FAIL] Phase 7 read-only file write should fail with error.\n");
            return 1;
        }

        fs::path ext_dir = tmp_dir / "p7_ext_outside";
        fs::create_directories(ext_dir, ec);
        std::string ext_wav = (ext_dir / "external_untracked.wav").string();
        write_test_wav_file(ext_wav, 44100, 1500, 120.0f, true);
        // Move ext_wav to a sibling dir outside watched tmp_dir
        TempDirGuard ext_tmp("db_library_ext");
        std::string ext_outside = (ext_tmp.path() / "external_untracked.wav").string();
        write_test_wav_file(ext_outside, 44100, 1500, 120.0f, true);
        p7_ui.play_external_file(ext_outside);
        int ext_idx = static_cast<int>(p7_ui.all_tracks.size()) - 1;
        if (ext_idx < 0 || p7_ui.all_tracks[ext_idx].in_library || db.has_track_by_filepath(ext_outside)) {
            std::fprintf(stderr, "[FAIL] Phase 7 external file outside watched folders was wrongly inserted into DB.\n");
            return 1;
        }
        p7_ui.open_metadata_editor_single(ext_idx);
        std::snprintf(p7_ui.metadata_editor.title, sizeof(p7_ui.metadata_editor.title), "External Edited Title");
        p7_ui.metadata_editor.dirty_field_mask |= xcm::OVR_TITLE;
        if (p7_ui.metadata_editor.all_targets_tracked ||
            p7_ui.metadata_editor_apply_save(xcm::MetadataSaveMode::DatabaseOnly) ||
            p7_ui.metadata_editor_apply_save(xcm::MetadataSaveMode::Both) ||
            !p7_ui.metadata_editor_apply_save(xcm::MetadataSaveMode::FileOnly) ||
            p7_ui.all_tracks[ext_idx].title != "External Edited Title" ||
            db.has_track_by_filepath(ext_outside)) {
            std::fprintf(stderr, "[FAIL] Phase 7 untracked/external file Save Mode enforcement failed.\n");
            return 1;
        }
        audio.stop();

        // Structured query search engine
        std::snprintf(p7_ui.search_query, sizeof(p7_ui.search_query), "?artist=\"daft punk\"&album=\"homework\"");
        p7_ui.rebuild_library_filters();
        if (p7_ui.filtered_track_indices.size() != 2) return 1;

        std::snprintf(p7_ui.search_query, sizeof(p7_ui.search_query), "?artist=\"daft punk\"&composer=\"thomas bangalter\"&bpm=\"128\"");
        p7_ui.rebuild_library_filters();
        if (p7_ui.filtered_track_indices.size() != 1 ||
            p7_ui.all_tracks[p7_ui.filtered_track_indices[0]].title != "Aerodynamic") {
            std::fprintf(stderr, "[FAIL] Phase 7 structured query ?artist&composer&bpm failed.\n");
            return 1;
        }

        std::snprintf(p7_ui.search_query, sizeof(p7_ui.search_query), "?artist=\"Кино & Đorđe\"&year=\"2026\"");
        p7_ui.rebuild_library_filters();
        if (p7_ui.filtered_track_indices.size() != 1) {
            std::fprintf(stderr, "[FAIL] Phase 7 structured query with embedded '&' inside quotes failed.\n");
            return 1;
        }

        p7_ui.search_query[0] = '\0';
        p7_ui.reset_library_filter_selections();
        p7_ui.rebuild_library_filters();
        p7_ui.apply_artist_column_sort(xcm::ART_COL_TRACKS, false);
        p7_ui.apply_album_column_sort(xcm::ALB_COL_YEAR, false);
        if (p7_ui.artist_filters.empty() || !p7_ui.artist_filters[0].is_all_row ||
            p7_ui.album_filters.empty()  || !p7_ui.album_filters[0].is_all_row) {
            return 1;
        }
        p7_ui.play_filtered_tracks_from_row(1);
        if (p7_ui.queue_track_indices.size() != p7_ui.filtered_track_indices.size() ||
            p7_ui.active_queue_pos != 1) {
            return 1;
        }
    }
    std::printf("  [OK] Phase 7 Extended Metadata Engine (28 Cols, DB Overrides, TagLib Write/Batch/RO, ?field Query)\n");

    // 4. Phase 8: Active Queue Multi-Selection, Untracked Session Persist, Sort/Crop/Dedup/Path, Cached Active Playback
    {
        xcm::DatabaseManager leg_qdb;
        if (!leg_qdb.open(":memory:")) return 1;
        sqlite3_exec(leg_qdb.handle(), "DROP TABLE IF EXISTS session_queue;", nullptr, nullptr, nullptr);
        sqlite3_exec(leg_qdb.handle(),
                     "CREATE TABLE session_queue (position INTEGER PRIMARY KEY, track_id INTEGER NOT NULL);",
                     nullptr, nullptr, nullptr);
        if (!leg_qdb.initialize_schema()) return 1;

        fs::path p8_lib_dir = tmp_dir / "p8_library";
        fs::path p8_ext_dir = tmp_dir / "p8_external_dir";
        fs::create_directories(p8_lib_dir, ec);
        fs::create_directories(p8_ext_dir, ec);

        std::string p8_t1   = (p8_lib_dir / "02_B_Track.wav").string();
        std::string p8_t2   = (p8_lib_dir / "01_A_Track.wav").string();
        std::string p8_t3   = (p8_lib_dir / "03_C_Track.wav").string();
        std::string p8_ext1 = (p8_ext_dir / "z_ext_beta.wav").string();
        std::string p8_ext2 = (p8_ext_dir / "a_ext_alpha.wav").string();

        write_test_wav_file(p8_t1, 44100, 1200, 122.0f, true);
        write_test_wav_file(p8_t2, 44100, 1200, 126.0f, false);
        write_test_wav_file(p8_t3, 44100, 1200, 130.0f, true);
        write_test_wav_file(p8_ext1, 44100, 1200, 118.0f, true);
        write_test_wav_file(p8_ext2, 44100, 1200, 124.0f, false);

        auto tag_file = [](const std::string& fp, const char* title, const char* artist, const char* album) {
            xcm::TrackTagUpdate u{};
            u.field_mask = xcm::OVR_TITLE | xcm::OVR_ARTIST | xcm::OVR_ALBUM;
            u.title  = title;
            u.artist = artist;
            u.album  = album;
            return xcm::LibraryScanner::write_tags_to_file(fp, u);
        };
        if (!tag_file(p8_t1, "Zulu Song", "Artist One", "Album Alpha") ||
            !tag_file(p8_t2, "Alpha Song", "Artist One", "Album Beta") ||
            !tag_file(p8_t3, "Middle Song", "Artist Two", "Album Alpha") ||
            !tag_file(p8_ext1, "External Beta", "Guest DJ", "Guest Promo") ||
            !tag_file(p8_ext2, "External Alpha", "Guest DJ", "Guest Promo")) {
            return 1;
        }

        xcm::DatabaseManager p8_db;
        if (!p8_db.open(":memory:")) return 1;
        p8_db.add_library_folder(p8_lib_dir.string());
        xcm::LibraryScanner p8_scan;
        if (p8_scan.scan_directories_sync(p8_db, {p8_lib_dir.string()}) != 3) return 1;

        xcm::UiState p8_ui;
        p8_ui.init_defaults(nullptr, &p8_db);
        p8_ui.queue_play_tracks({0, 1, 2});

        p8_ui.select_queue_pos(0, false, false);
        p8_ui.select_queue_pos(2, true, false);
        auto sel_pos = p8_ui.get_selected_queue_positions();
        if (sel_pos.size() != 2 || sel_pos[0] != 0 || sel_pos[1] != 2) return 1;
        p8_ui.queue_invert_selection();
        sel_pos = p8_ui.get_selected_queue_positions();
        if (sel_pos.size() != 1 || sel_pos[0] != 1) return 1;
        p8_ui.select_queue_pos(0, false, false);
        p8_ui.select_queue_pos(2, false, true);
        if (p8_ui.get_selected_queue_positions().size() != 3) return 1;
        p8_ui.queue_select_none();
        if (!p8_ui.get_selected_queue_positions().empty()) return 1;
        p8_ui.queue_select_all();
        if (p8_ui.get_selected_queue_positions().size() != 3) return 1;

        size_t ext_added = p8_ui.add_directory_to_queue(p8_ext_dir.string());
        if (ext_added != 2 || p8_ui.queue_track_indices.size() != 5) return 1;
        int ext_tidx = p8_ui.queue_track_indices[3];
        if (p8_ui.all_tracks[ext_tidx].in_library || p8_ui.all_tracks[ext_tidx].track_id != 0) return 1;
        if (p8_db.load_all_tracks().size() != 3 || p8_db.has_track_by_filepath(p8_ext1)) return 1;
        p8_ui.set_track_rating(ext_tidx, 5);
        if (p8_ui.all_tracks[ext_tidx].rating != 0) return 1;

        p8_ui.save_session_to_db(true);
        xcm::DbSessionState raw_sess;
        if (!p8_db.load_session_state(raw_sess) || raw_sess.queue_items.size() != 5 ||
            raw_sess.queue_items[3].track_id != 0 || raw_sess.queue_items[3].filepath.empty()) {
            return 1;
        }
        xcm::UiState p8_reloaded;
        p8_reloaded.init_defaults(nullptr, &p8_db);
        if (p8_reloaded.queue_track_indices.size() != 5 || p8_db.load_all_tracks().size() != 3) return 1;
        const auto& restored_ext = p8_reloaded.all_tracks[p8_reloaded.queue_track_indices[3]];
        if (restored_ext.in_library || restored_ext.track_id != 0 || restored_ext.artist != "Guest DJ") return 1;

        // 5 Queue Sort modes
        p8_ui.queue_jump_to(1);
        std::string active_fp_before_sort = p8_ui.current_track()->filepath;
        p8_ui.select_queue_pos(0, false, false);
        p8_ui.select_queue_pos(3, true, false);
        std::unordered_set<std::string> sel_fps_before;
        for (int sp : p8_ui.get_selected_queue_positions()) {
            sel_fps_before.insert(p8_ui.all_tracks[p8_ui.queue_track_indices[sp]].filepath);
        }
        const xcm::QueueSortMode sort_modes[] = {
            xcm::QueueSortMode::ByTitle,
            xcm::QueueSortMode::ByFilename,
            xcm::QueueSortMode::ByPathAndFilename,
            xcm::QueueSortMode::Reverse,
            xcm::QueueSortMode::Randomize
        };
        for (xcm::QueueSortMode sm : sort_modes) {
            p8_ui.queue_sort(sm);
            if (!p8_ui.current_track() || p8_ui.current_track()->filepath != active_fp_before_sort) return 1;
            std::unordered_set<std::string> sel_fps_after;
            for (int sp : p8_ui.get_selected_queue_positions()) {
                sel_fps_after.insert(p8_ui.all_tracks[p8_ui.queue_track_indices[sp]].filepath);
            }
            if (sel_fps_after != sel_fps_before) return 1;
            if (sm == xcm::QueueSortMode::ByTitle) {
                if (p8_ui.all_tracks[p8_ui.queue_track_indices.front()].title != "Alpha Song" ||
                    p8_ui.all_tracks[p8_ui.queue_track_indices.back()].title != "Zulu Song") {
                    return 1;
                }
            }
        }

        // Duplicates & Missing items
        int active_tidx = p8_ui.queue_track_indices[p8_ui.active_queue_pos];
        p8_ui.queue_enqueue_tracks({active_tidx, p8_ui.queue_track_indices[0]});
        if (p8_ui.queue_remove_duplicates() != 2 || p8_ui.queue_track_indices.size() != 5 || p8_ui.has_cached_active_track) return 1;
        p8_ui.queue_enqueue_tracks({p8_ui.queue_track_indices[0]});
        int missing_qpos = static_cast<int>(p8_ui.queue_track_indices.size()) - 1;
        std::string cp_err;
        if (!p8_ui.queue_change_entry_path(missing_qpos, (tmp_dir / "does_not_exist_12345.wav").string(), &cp_err)) return 1;
        if (p8_ui.queue_remove_missing_items() != 1 || p8_ui.queue_track_indices.size() != 5) return 1;

        // Change Entry Path updates local queue only
        int tracked_qpos = -1;
        for (int q = 0; q < static_cast<int>(p8_ui.queue_track_indices.size()); ++q) {
            if (p8_ui.all_tracks[p8_ui.queue_track_indices[q]].in_library && q != p8_ui.active_queue_pos) {
                tracked_qpos = q;
                break;
            }
        }
        uint64_t orig_tid = p8_ui.all_tracks[p8_ui.queue_track_indices[tracked_qpos]].track_id;
        std::string orig_fp = p8_ui.all_tracks[p8_ui.queue_track_indices[tracked_qpos]].filepath;
        std::string p8_ext3 = (p8_ext_dir / "c_ext_changed.wav").string();
        write_test_wav_file(p8_ext3, 44100, 1200, 121.0f, true);
        tag_file(p8_ext3, "Changed Local Entry", "Local Override", "No DB Album");
        if (!p8_ui.queue_change_entry_path(tracked_qpos, p8_ext3, &cp_err) ||
            p8_ui.all_tracks[p8_ui.queue_track_indices[tracked_qpos]].title != "Changed Local Entry") return 1;
        xcm::DbTrackRecord check_orig_db;
        if (!p8_db.load_track_by_id(orig_tid, check_orig_db) || check_orig_db.filepath != orig_fp ||
            p8_db.has_track_by_filepath(p8_ext3) || p8_db.load_all_tracks().size() != 3) return 1;

        // Cached active playback across Remove Selected, Crop Selection, Clear Playlist until EOF
        p8_ui.repeat_mode = xcm::RepeatMode::Off;
        p8_ui.queue_jump_to(0);
        std::string playing_title = p8_ui.current_track()->title;
        p8_ui.select_queue_pos(0, false, false);
        p8_ui.queue_remove_selected();
        if (!p8_ui.has_cached_active_track || p8_ui.active_queue_pos != -1 ||
            !p8_ui.current_track() || p8_ui.current_track()->title != playing_title) return 1;
        p8_ui.tick(5.0);
        if (p8_ui.playback_status != xcm::PlaybackStatus::Stopped || p8_ui.has_cached_active_track) return 1;

        p8_ui.queue_jump_to(0);
        p8_ui.select_queue_pos(1, false, false);
        p8_ui.queue_crop_selection();
        if (!p8_ui.has_cached_active_track || p8_ui.queue_track_indices.size() != 1) return 1;

        p8_ui.queue_jump_to(0);
        p8_ui.transport_pause_toggle();
        p8_ui.queue_clear();
        if (!p8_ui.has_cached_active_track || !p8_ui.queue_track_indices.empty() ||
            p8_ui.playback_status != xcm::PlaybackStatus::Paused) return 1;
        p8_ui.transport_play();
        if (p8_ui.playback_status != xcm::PlaybackStatus::Playing || !p8_ui.has_cached_active_track) return 1;
        p8_ui.tick(5.0);
        if (p8_ui.playback_status != xcm::PlaybackStatus::Stopped || p8_ui.has_cached_active_track) return 1;

        // Context menu Search Artist / Album & DB-only Remove from Library
        p8_ui.workspace_tab = xcm::WorkspaceTab::AutoDJ;
        p8_ui.search_library_artist("Artist One");
        if (p8_ui.workspace_tab != xcm::WorkspaceTab::MediaLibrary ||
            std::string(p8_ui.search_query) != "?artist=\"Artist One\"" ||
            p8_ui.filtered_track_indices.size() != 2) return 1;
        p8_ui.search_library_album("Album Alpha");
        if (std::string(p8_ui.search_query) != "?album=\"Album Alpha\"" ||
            p8_ui.filtered_track_indices.size() != 2) return 1;
        int rem_idx = p8_ui.filtered_track_indices[0];
        std::string rem_fp = p8_ui.all_tracks[rem_idx].filepath;
        if (p8_ui.remove_tracks_from_library({rem_idx}) != 1 ||
            p8_db.load_all_tracks().size() != 2 || !fs::exists(rem_fp, ec)) return 1;
    }
    std::printf("  [OK] Phase 8 Active Queue Expansion (Multi-Sel, Untracked Persist, Cached Playback, Sort/Crop/Path)\n");

    // 5. Track N1: Pre-N1 28->29 Column Layout Migration (appends COL_SOURCE = 28 cleanly)
    {
        xcm::DbTableLayout leg_layout;
        leg_layout.visibility_mask = (1ULL << xcm::COL_TITLE) | (1ULL << xcm::COL_ARTIST);
        leg_layout.sort_col_id     = xcm::COL_ARTIST;
        leg_layout.sort_ascending  = false;
        leg_layout.column_order.resize(28);
        leg_layout.column_widths.resize(28, 80.0f);
        for (int c = 0; c < 28; ++c) leg_layout.column_order[c] = static_cast<int16_t>(c);
        leg_layout.column_widths[xcm::COL_TITLE] = 245.0f;

        xcm::DatabaseManager mig_db;
        if (!mig_db.open(":memory:")) return 1;
        xcm::DbSessionState leg_s;
        leg_s.sort_column_idx     = xcm::COL_ARTIST;
        leg_s.sort_ascending      = false;
        leg_s.tracks_table_layout = leg_layout.serialize();
        mig_db.save_session_state(leg_s);

        xcm::UiState mig_ui;
        mig_ui.init_defaults(nullptr, &mig_db);
        if (xcm::COL_COUNT != 29 ||
            mig_ui.tracks_table_layout.column_order.size() != 29 ||
            mig_ui.tracks_table_layout.column_widths.size() != 29 ||
            mig_ui.tracks_table_layout.column_order[28] != xcm::COL_SOURCE ||
            std::fabs(mig_ui.tracks_table_layout.column_widths[xcm::COL_TITLE] - 245.0f) > 0.1f ||
            mig_ui.sort_column_idx != xcm::COL_ARTIST ||
            !mig_ui.is_column_visible(xcm::COL_TITLE) ||
            !mig_ui.is_column_visible(xcm::COL_ARTIST) ||
            !mig_ui.is_column_visible(xcm::COL_SOURCE)) {
            std::fprintf(stderr, "[FAIL] Pre-N1 28->29 COL_SOURCE column layout migration failed.\n");
            return 1;
        }
    }

    // 6. Phase 14: Dirty-Tracked Session Persistence (0 idle writes; session-only updates skip session_queue rewrite!)
    {
        xcm::DatabaseManager dirty_db;
        if (!dirty_db.open(":memory:")) return 1;
        dirty_db.add_library_folder(tmp_dir.string());
        scanner.scan_directories_sync(dirty_db, {tmp_dir.string()});

        xcm::UiState dirty_ui;
        dirty_ui.init_defaults(nullptr, &dirty_db);
        dirty_ui.queue_play_tracks({0, 1});
        dirty_ui.transport_stop();
        dirty_ui.save_session_to_db(true);

        const uint64_t sess_after_init = dirty_db.session_row_write_count();
        const uint64_t q_after_init    = dirty_db.session_queue_write_count();

        // Simulate 16 seconds of idle ticks (3+ autosave intervals) -> MUST perform 0 SQLite writes!
        for (int i = 0; i < 16; ++i) {
            dirty_ui.tick(1.0);
        }
        if (dirty_db.session_row_write_count() != sess_after_init ||
            dirty_db.session_queue_write_count() != q_after_init) {
            std::fprintf(stderr, "[FAIL] Phase 14 idle autosave wrote to SQLite unexpectedly (sess=%llu->%llu, q=%llu->%llu).\n",
                         static_cast<unsigned long long>(sess_after_init),
                         static_cast<unsigned long long>(dirty_db.session_row_write_count()),
                         static_cast<unsigned long long>(q_after_init),
                         static_cast<unsigned long long>(dirty_db.session_queue_write_count()));
            return 1;
        }

        // Mutate volume only -> next autosave must update session_state (+1) while skipping session_queue (+0)!
        dirty_ui.volume_pct = 51.0f;
        dirty_ui.tick(5.5);
        if (dirty_db.session_row_write_count() != sess_after_init + 1 ||
            dirty_db.session_queue_write_count() != q_after_init) {
            std::fprintf(stderr, "[FAIL] Phase 14 session-only mutation unexpectedly rewrote session_queue.\n");
            return 1;
        }

        // Mutate queue -> next autosave updates both session_state (+1) and session_queue (+1)
        dirty_ui.queue_enqueue_tracks({2});
        dirty_ui.tick(5.5);
        if (dirty_db.session_row_write_count() != sess_after_init + 2 ||
            dirty_db.session_queue_write_count() != q_after_init + 1) {
            std::fprintf(stderr, "[FAIL] Phase 14 queue mutation did not persist session_queue cleanly.\n");
            return 1;
        }
    }

    // 7. Phase 14: XDG Data Home DB Path Resolution, --portable, --db-path & WAL-Safe Legacy Migration
    {
        fs::path xdg_root   = tmp_dir / "xdg_data_home";
        fs::path legacy_cwd = tmp_dir / "legacy_cwd";
        fs::path exe_dir    = tmp_dir / "portable_bin";
        fs::create_directories(xdg_root, ec);
        fs::create_directories(legacy_cwd, ec);
        fs::create_directories(exe_dir, ec);

        // (a) Explicit --db-path override
        {
            xcm::DbPathOptions opt{};
            opt.explicit_db_path = (tmp_dir / "custom_dir" / "my.db").string();
            auto res = xcm::resolve_database_path(opt);
            if (res.db_path != opt.explicit_db_path || res.migrated_legacy) {
                std::fprintf(stderr, "[FAIL] Phase 14 --db-path resolution failed.\n");
                return 1;
            }
        }

        // (b) Portable mode resolves alongside executable directory
        {
            xcm::DbPathOptions opt{};
            opt.portable_mode = true;
            opt.override_exe_dir = exe_dir.string();
            auto res = xcm::resolve_database_path(opt);
            if (res.db_path != (exe_dir / "xcmusic.db").string()) {
                std::fprintf(stderr, "[FAIL] Phase 14 --portable DB path resolution failed (%s).\n", res.db_path.c_str());
                return 1;
            }
        }

        // (c) Create a real WAL-mode legacy ./xcmusic.db with tracks + playlist, then resolve under XDG_DATA_HOME
        const std::string legacy_db_file = (legacy_cwd / "xcmusic.db").string();
        size_t expected_legacy_tracks = 0;
        {
            xcm::DatabaseManager legacy_real;
            if (!legacy_real.open(legacy_db_file)) {
                std::fprintf(stderr, "[FAIL] Phase 14 failed to create legacy WAL test DB.\n");
                return 1;
            }
            legacy_real.add_library_folder(tmp_dir.string());
            scanner.scan_directories_sync(legacy_real, {tmp_dir.string()});
            legacy_real.create_playlist("Migrated Legacy Mix");
            expected_legacy_tracks = legacy_real.load_all_tracks().size();
            if (expected_legacy_tracks < 3) {
                std::fprintf(stderr, "[FAIL] Phase 14 legacy WAL DB failed to populate test tracks.\n");
                return 1;
            }
        }

        {
            xcm::DbPathOptions opt{};
            opt.override_xdg_data_home = xdg_root.string();
            opt.override_cwd = legacy_cwd.string();
            auto res = xcm::resolve_database_path(opt);
            const std::string expected_xdg_db = (xdg_root / "xcMusic" / "xcmusic.db").string();
            if (!res.migrated_legacy || res.db_path != expected_xdg_db ||
                !fs::exists(expected_xdg_db, ec) || !fs::exists(legacy_db_file, ec)) {
                std::fprintf(stderr, "[FAIL] Phase 14 XDG legacy DB migration failed (mig=%d, path=%s, note=%s).\n",
                             res.migrated_legacy ? 1 : 0,
                             res.db_path.c_str(), res.migration_note.c_str());
                return 1;
            }

            // Open migrated XDG DB and verify intact tracks & playlists
            xcm::DatabaseManager migrated_db;
            if (!migrated_db.open(expected_xdg_db) ||
                migrated_db.load_all_tracks().size() != expected_legacy_tracks ||
                migrated_db.list_playlists().size() != 1 ||
                migrated_db.list_playlists()[0].name != "Migrated Legacy Mix") {
                std::fprintf(stderr, "[FAIL] Phase 14 migrated XDG DB contents verification failed.\n");
                return 1;
            }

            // Second call must NOT re-migrate since XDG target already exists
            auto res2 = xcm::resolve_database_path(opt);
            if (res2.migrated_legacy || res2.db_path != expected_xdg_db) {
                std::fprintf(stderr, "[FAIL] Phase 14 subsequent XDG resolve unexpectedly re-migrated.\n");
                return 1;
            }
        }

        // (d) Verify $HOME/.local/share/xcMusic/xcmusic.db fallback when XDG_DATA_HOME is unset
        {
            fs::path fake_home = tmp_dir / "fake_home";
            fs::create_directories(fake_home, ec);
            xcm::DbPathOptions opt{};
            opt.override_home = fake_home.string();
            opt.override_cwd  = fake_home.string(); // no legacy db here
            auto res = xcm::resolve_database_path(opt);
            const std::string expected_home_db = (fake_home / ".local" / "share" / "xcMusic" / "xcmusic.db").string();
            if (res.db_path != expected_home_db || res.migrated_legacy) {
                std::fprintf(stderr, "[FAIL] Phase 14 $HOME/.local/share fallback failed (got=%s).\n",
                             res.db_path.c_str());
                return 1;
            }
        }
    }
    std::printf("  [OK] Phase 14 Persistence & Paths (Dirty-Tracked 0-Write Idle Autosave, XDG/Portable/WAL-Safe Migration)\n");

    // 8. Phase 15 (v0.8.1): Relational Numeric Search Engine (all operators, both syntaxes, 12 numeric fields, units, unset exclusion)
    {
        xcm::UiTrack t_modern{};
        t_modern.title           = "Neon Horizon";
        t_modern.artist          = "Synth Wave";
        t_modern.year            = 2016;
        t_modern.track_num       = 4;
        t_modern.disc_num        = 1;
        t_modern.rating          = 5;
        t_modern.bpm             = 128.0f;
        t_modern.duration_sec    = 245.0; // 4:05
        t_modern.bitrate_kbps    = 980;
        t_modern.play_count      = 12;
        t_modern.file_size_bytes = 25ULL * 1024ULL * 1024ULL; // 25 MB
        t_modern.sample_rate_hz  = 48000;
        t_modern.has_track_gain  = true;
        t_modern.track_gain_db   = -6.40f;
        t_modern.has_album_gain  = true;
        t_modern.album_gain_db   = -5.80f;

        xcm::UiTrack t_classic{};
        t_classic.title           = "<3 Classic";
        t_classic.artist          = "Old School";
        t_classic.year            = 1998;
        t_classic.track_num       = 1;
        t_classic.disc_num        = 2;
        t_classic.rating          = 2;
        t_classic.bpm             = 110.5f;
        t_classic.duration_sec    = 150.0; // 2:30
        t_classic.bitrate_kbps    = 320;
        t_classic.play_count      = 0;
        t_classic.file_size_bytes = 4ULL * 1024ULL * 1024ULL; // 4 MB
        t_classic.sample_rate_hz  = 44100;
        t_classic.has_track_gain  = true;
        t_classic.track_gain_db   = -2.10f;
        t_classic.has_album_gain  = false;

        xcm::UiTrack t_untagged{};
        t_untagged.title           = "Raw Demo";
        t_untagged.artist          = "Unknown";
        t_untagged.year            = 0;
        t_untagged.track_num       = 0;
        t_untagged.disc_num        = 0;
        t_untagged.rating          = 0;
        t_untagged.bpm             = 0.0f;
        t_untagged.duration_sec    = 0.0;
        t_untagged.bitrate_kbps    = 0;
        t_untagged.play_count      = 0;
        t_untagged.file_size_bytes = 0;
        t_untagged.sample_rate_hz  = 0;
        t_untagged.has_track_gain  = false;
        t_untagged.has_album_gain  = false;

        auto m = [](const xcm::UiTrack& trk, const char* q) {
            return xcm::UiState::matches_search_query(trk, q);
        };

        // Both operator-after-equals (?year=<2017) and direct (?year<2017) + quoted (?year="<2017") forms
        if (!m(t_modern, "?year=<2017") || !m(t_modern, "?year<2017") ||
            !m(t_modern, "?year<=2016") || !m(t_modern, "?year=<=2016") ||
            !m(t_modern, "?year=\"<2017\"") || !m(t_modern, "?date>=2016") ||
            m(t_modern, "?year>2016") || m(t_modern, "?year=<2016")) {
            std::fprintf(stderr, "[FAIL] Phase 15 relational year/date comparisons failed.\n");
            return 1;
        }

        // Strict exclusion of unset/missing values (0 / absent ReplayGain) on < and <=
        if (m(t_untagged, "?year=<2017") || m(t_untagged, "?year<=2025") ||
            m(t_untagged, "?track<5") || m(t_untagged, "?disc<=2") ||
            m(t_untagged, "?bpm<150") || m(t_untagged, "?bitrate<=320") ||
            m(t_untagged, "?samplerate<96000") || m(t_untagged, "?size<100MB") ||
            m(t_untagged, "?length<10:00") ||
            m(t_untagged, "?trackgain<=0") || m(t_untagged, "?albumgain<10") ||
            m(t_classic, "?albumgain<=0")) {
            std::fprintf(stderr, "[FAIL] Phase 15 unset numeric / absent ReplayGain exclusion failed.\n");
            return 1;
        }

        // Text field with leading '<' must remain exact text match (zero regression)
        if (!m(t_classic, "?title=\"<3 Classic\"") || m(t_modern, "?artist<Z")) {
            std::fprintf(stderr, "[FAIL] Phase 15 text field literal '<' / operator rejection failed.\n");
            return 1;
        }

        // Valid 0 values for rating & playcount
        if (!m(t_untagged, "?rating<=2") || !m(t_untagged, "?rating=0") ||
            !m(t_classic, "?playcount=0") || !m(t_classic, "?plays<5") ||
            !m(t_modern, "?plays>=10&rating=>3")) {
            std::fprintf(stderr, "[FAIL] Phase 15 rating / playcount relational filtering failed.\n");
            return 1;
        }

        // Track, disc, BPM, duration (MM:SS / seconds / min), bitrate, filesize (KB/MB/GB), samplerate (Hz/kHz), ReplayGain (dB)
        if (!m(t_modern, "?track>=4&disc=1&bpm=>=124&bpm<=130") ||
            !m(t_classic, "?track<3&disc>=2&bpm=110.5") ||
            !m(t_modern, "?length>3:30&duration<=5m&length=4:05") ||
            !m(t_classic, "?duration=150s&length<3:00") ||
            !m(t_modern, "?bitrate>=900kbps&bitrate<1200") ||
            !m(t_classic, "?bitrate=320kbps") ||
            !m(t_modern, "?size>=20MB&filesize<30MB&size=25MB") ||
            !m(t_classic, "?size>=4096KB&size<5MB") ||
            !m(t_modern, "?samplerate>=48kHz&samplerate=48000") ||
            !m(t_classic, "?samplerate=44.1kHz&samplerate<48kHz") ||
            !m(t_modern, "?track_gain<=-6dB&trackgain>-7&album_gain>=-6.0dB&albumgain<-5.0dB") ||
            !m(t_classic, "?trackgain>-3dB&albumgain=\"\"")) {
            std::fprintf(stderr, "[FAIL] Phase 15 numeric attributes / unit suffix relational queries failed.\n");
            return 1;
        }

        // Compound & range chaining across mixed text + numeric attributes
        if (!m(t_modern, "?year=>=2010&year=<2020&bpm>=120&bpm<=132&rating>=4&artist=\"Synth Wave\"") ||
            m(t_classic, "?year=>=2010&year=<2020&bpm>=120&bpm<=132&rating>=4")) {
            std::fprintf(stderr, "[FAIL] Phase 15 compound & range query failed.\n");
            return 1;
        }
    }
    std::printf("  [OK] Phase 15 Relational Numeric Search Engine (=, <, <=, >, >=, 12 numeric fields, units, unset exclusion)\n");

    // 8b. Phase 19 (v1.2.0): Attribute-Scoped OR ('|'), Cross-Attribute Rejection & ?mir Filter
    {
        xcm::UiTrack t_daft{};
        t_daft.track_id    = 101;
        t_daft.in_library  = true;
        t_daft.title       = "Rock | Roll";
        t_daft.artist      = "Daft Punk";
        t_daft.album       = "Discovery";
        t_daft.genre       = "Electronic";
        t_daft.codec_type  = "FLAC";
        t_daft.year        = 2001;
        t_daft.bpm         = 123.0f;
        t_daft.camelot_key = 7; // 8A (Am)
        t_daft.mir_status  = 1;
        t_daft.mir_version = xcm::kCurrentMirVersion; // v5
        t_daft.mir_origin  = xcm::TrackMirOrigin::Local;
        t_daft.source_kind = xcm::TrackSourceKind::LocalOnly;

        xcm::UiTrack t_kav{};
        t_kav.track_id    = 102;
        t_kav.in_library  = true;
        t_kav.title       = "A=B";
        t_kav.artist      = "Kavinsky";
        t_kav.album       = "OutRun";
        t_kav.genre       = "Synthwave";
        t_kav.codec_type  = "Opus";
        t_kav.year        = 2022;
        t_kav.bpm         = 118.0f;
        t_kav.camelot_key = 8; // 9A
        t_kav.mir_status  = 1;
        t_kav.mir_version = xcm::kMinPlayableMirVersion; // legacy v4
        t_kav.mir_origin  = xcm::TrackMirOrigin::Local;
        t_kav.source_kind = xcm::TrackSourceKind::Both;

        xcm::UiTrack t_peer_fb{};
        t_peer_fb.track_id                  = 103;
        t_peer_fb.in_library                = true;
        t_peer_fb.title                     = "Borrowed Grid";
        t_peer_fb.artist                    = "Justice";
        t_peer_fb.album                     = "Cross";
        t_peer_fb.genre                     = "";
        t_peer_fb.codec_type                = "MP3";
        t_peer_fb.year                      = 1988;
        t_peer_fb.bpm                       = 130.0f;
        t_peer_fb.mir_status                = 1;
        t_peer_fb.mir_version               = xcm::kCurrentMirVersion;
        t_peer_fb.mir_origin                = xcm::TrackMirOrigin::Peer;
        t_peer_fb.mir_fallback_synthetic_id = 9001;
        t_peer_fb.source_kind               = xcm::TrackSourceKind::LocalOnly;

        xcm::UiTrack t_no_mir{};
        t_no_mir.track_id    = 104;
        t_no_mir.in_library  = true;
        t_no_mir.title       = "Unanalyzed Sketch";
        t_no_mir.artist      = "Other Artist";
        t_no_mir.year        = 0;
        t_no_mir.bpm         = 0.0f;
        t_no_mir.mir_status  = 0;
        t_no_mir.mir_version = 0;
        t_no_mir.mir_origin  = xcm::TrackMirOrigin::None;

        xcm::UiTrack t_failed_mir{};
        t_failed_mir.track_id    = 105;
        t_failed_mir.in_library  = true;
        t_failed_mir.title       = "Corrupt Beat";
        t_failed_mir.artist      = "Other Artist";
        t_failed_mir.mir_status  = 2;
        t_failed_mir.mir_version = xcm::kCurrentMirVersion;
        t_failed_mir.mir_origin  = xcm::TrackMirOrigin::None;

        auto m = [](const xcm::UiTrack& trk, const char* q) {
            return xcm::UiState::matches_search_query(trk, q);
        };

        // 1. Attribute-scoped OR on text fields (quoted, unquoted, spaces around '|', literal '|' & '=' inside quotes)
        if (!m(t_daft, "?artist=\"Daft Punk\"|\"Kavinsky\"") ||
            !m(t_kav,  "?artist=\"Daft Punk\"|\"Kavinsky\"") ||
            m(t_peer_fb, "?artist=\"Daft Punk\"|\"Kavinsky\"") ||
            !m(t_daft, "?artist=\"Daft Punk\" | \"Kavinsky\"") ||
            !m(t_kav,  "?codec=FLAC|Opus") ||
            !m(t_daft, "?codec=FLAC|Opus") ||
            m(t_peer_fb, "?codec=FLAC|Opus") ||
            !m(t_daft, "?title=\"Rock | Roll\"|\"A=B\"") ||
            !m(t_kav,  "?title=\"Rock | Roll\"|\"A=B\"") ||
            !m(t_peer_fb, "?genre=\"\"|\"Electronic\"") ||
            !m(t_daft,    "?genre=\"\"|\"Electronic\"") ||
            m(t_kav,      "?genre=\"\"|\"Electronic\"") ||
            !m(t_daft, "?key=\"8A\"|\"9A\"") ||
            !m(t_kav,  "?key=\"8A\"|\"9A\"")) {
            std::fprintf(stderr, "[FAIL] Phase 19 attribute-scoped text OR ('|') matching failed.\n");
            return 1;
        }

        // 2. Attribute-scoped OR on numeric fields (exact alternatives + per-branch relational ranges + unset exclusion)
        if (!m(t_daft, "?year=2001|2022") ||
            !m(t_kav,  "?year=2001|2022") ||
            m(t_peer_fb, "?year=2001|2022") ||
            !m(t_peer_fb, "?year<1990|>=2020") ||
            !m(t_kav,     "?year<1990|>=2020") ||
            m(t_daft,     "?year<1990|>=2020") ||
            m(t_no_mir,   "?year<1990|>=2020") ||
            !m(t_peer_fb, "?year=<1990|=>=2020") ||
            !m(t_kav,     "?year=\"<1990\"|\">=2020\"") ||
            !m(t_kav,     "?bpm<120|>=128") ||
            !m(t_peer_fb, "?bpm<120|>=128") ||
            m(t_daft,     "?bpm<120|>=128") ||
            m(t_no_mir,   "?bpm<120|>=128")) {
            std::fprintf(stderr, "[FAIL] Phase 19 attribute-scoped numeric OR ('|') matching failed.\n");
            return 1;
        }

        // 3. Combined '&' + '|' across multiple attributes
        if (!m(t_daft, "?artist=\"Daft Punk\"|\"Kavinsky\"&year>=2001&codec=FLAC|Opus") ||
            !m(t_kav,  "?artist=\"Daft Punk\"|\"Kavinsky\"&year>=2001&codec=FLAC|Opus") ||
            m(t_peer_fb, "?artist=\"Daft Punk\"|\"Kavinsky\"&year>=2001&codec=FLAC|Opus")) {
            std::fprintf(stderr, "[FAIL] Phase 19 combined '&' and '|' query failed.\n");
            return 1;
        }

        // 4. Strict invalidation of cross-attribute OR and malformed pipe clauses (must match 0 tracks!)
        const char* kInvalidQueries[] = {
            "?artist=\"Daft Punk\"|year>=2001",
            "?artist=Daft Punk|year>=2001",
            "?artist=\"Daft Punk\"|album=\"Discovery\"",
            "?artist=\"Daft Punk\"|?year>=2001",
            "?year>=2001|artist=\"Daft Punk\"",
            "?artist=\"Daft Punk\"|>=2001",
            "?artist=\"Daft Punk\"|",
            "?artist=|\"Kavinsky\"",
            "?artist=\"Daft Punk\"||\"Kavinsky\"",
            "?artist|album=\"Daft Punk\""
        };
        for (const char* iq : kInvalidQueries) {
            if (m(t_daft, iq) || m(t_kav, iq) || m(t_peer_fb, iq) || m(t_no_mir, iq)) {
                std::fprintf(stderr, "[FAIL] Phase 19 invalid cross-attribute/malformed OR query matched unexpectedly: %s\n", iq);
                return 1;
            }
        }

        // 5. ?mir filter (true/false aliases + granular v5/v4/stale/failed/local/peer + '|' chaining)
        if (!m(t_daft, "?mir=true") || !m(t_kav, "?MIR=yes") || !m(t_peer_fb, "?mir=1") ||
            m(t_no_mir, "?mir=true") || m(t_failed_mir, "?mir=true") ||
            !m(t_no_mir, "?mir=false") || !m(t_failed_mir, "?mir=no") || !m(t_no_mir, "?mir=0") ||
            m(t_daft, "?mir=false") || m(t_peer_fb, "?mir=false") ||
            !m(t_daft, "?mir=v5") || m(t_kav, "?mir=v5") || !m(t_peer_fb, "?mir=v5") ||
            !m(t_kav, "?mir=v4") || !m(t_kav, "?mir=stale") || m(t_daft, "?mir=stale") ||
            !m(t_failed_mir, "?mir=failed") || m(t_no_mir, "?mir=failed") || m(t_daft, "?mir=failed") ||
            !m(t_daft, "?mir=local") || !m(t_kav, "?mir=local") || m(t_peer_fb, "?mir=local") ||
            !m(t_peer_fb, "?mir=peer") || m(t_daft, "?mir=peer") || m(t_no_mir, "?mir=peer") ||
            !m(t_no_mir, "?mir=false|stale") || !m(t_kav, "?mir=false|stale") || m(t_daft, "?mir=false|stale") ||
            !m(t_peer_fb, "?source=\"Local\"&mir=peer") || m(t_daft, "?source=\"Local\"&mir=peer")) {
            std::fprintf(stderr, "[FAIL] Phase 19 ?mir query filter checks failed.\n");
            return 1;
        }
    }
    std::printf("  [OK] Phase 19 Query Engine (Attribute-Scoped '|' OR, Cross-Attribute Rejection & ?mir Filter)\n");

    // 8c. Phase 19.5 (v1.2.1): Deferred Search Commit ([Search]/Enter/Esc) & Exact-Offset Syntax Diagnostics
    {
        auto check_err = [](const char* q, size_t expected_pos, const char* expected_substr) -> bool {
            const auto pq = xcm::UiState::parse_search_query(q);
            if (!pq.has_error || pq.error_pos != expected_pos ||
                pq.error_message.find(expected_substr) == std::string::npos) {
                std::fprintf(stderr,
                             "[FAIL] Phase 19.5 diagnostic mismatch for '%s': has_err=%d pos=%zu (want %zu) msg='%s'\n",
                             q, pq.has_error ? 1 : 0, pq.error_pos, expected_pos, pq.error_message.c_str());
                return false;
            }
            return true;
        };

        if (!check_err("?artst=\"Daft Punk\"", 1, "Unknown attribute") ||
            !check_err("  ?artst=\"Daft\"", 3, "Unknown attribute") ||
            !check_err("?artist", 7, "Missing operator") ||
            !check_err("?artist=\"Daft Punk", 8, "Unterminated quote") ||
            !check_err("?artist=\"Daft\"foo", 14, "Expected '&' or '|'") ||
            !check_err("?artist=\"Daft Punk\"|year>=2001", 20, "Cross-attribute '|'") ||
            !check_err("?artist=\"Daft Punk\"|", 19, "Empty value") ||
            !check_err("?artist=|\"Kavinsky\"", 8, "Empty value") ||
            !check_err("?artist|album=\"Daft\"", 7, "Invalid '|'") ||
            !check_err("?artist>=2001", 7, "numeric fields") ||
            !check_err("?artist=\"Daft\"|>=2001", 15, "numeric fields") ||
            !check_err("?year=abc", 6, "Invalid year") ||
            !check_err("?bpm=fast", 5, "Invalid BPM") ||
            !check_err("?length=long", 8, "Invalid duration") ||
            !check_err("?size=huge", 6, "Invalid file size") ||
            !check_err("?samplerate=cd", 12, "Invalid sample rate") ||
            !check_err("?trackgain=loud", 11, "Invalid ReplayGain") ||
            !check_err("?mir=maybe", 5, "Unknown MIR value") ||
            !check_err("?source=cloud", 8, "Unknown source") ||
            !check_err("?key=notakey", 5, "Unrecognized key")) {
            return 1;
        }

        const auto valid_pq = xcm::UiState::parse_search_query(
            "?artist=\"Daft Punk\"|\"Kavinsky\"&year<1990|>=2020&mir=true|stale&key=\"8A\"|\"Am\"");
        if (valid_pq.has_error || !valid_pq.error_message.empty() || valid_pq.clauses.size() != 4) {
            std::fprintf(stderr, "[FAIL] Phase 19.5 valid compound query unexpectedly reported an error: %s\n",
                         valid_pq.error_message.c_str());
            return 1;
        }

        // Deferred commit behavior: typing into search_input must NOT filter until commit_search_query()
        xcm::UiState defer_ui;
        defer_ui.init_defaults(nullptr, &db);
        const size_t full_cnt = defer_ui.filtered_track_indices.size();
        if (full_cnt < 2 || defer_ui.is_search_input_dirty() || defer_ui.active_parsed_query.has_error) {
            std::fprintf(stderr, "[FAIL] Phase 19.5 initial deferred search state invalid.\n");
            return 1;
        }

        std::snprintf(defer_ui.search_input, sizeof(defer_ui.search_input), "?artist=\"Nonexistent\"");
        if (!defer_ui.is_search_input_dirty() ||
            std::string(defer_ui.search_query) != "" ||
            defer_ui.filtered_track_indices.size() != full_cnt) {
            std::fprintf(stderr, "[FAIL] Phase 19.5 draft search_input prematurely altered active filter.\n");
            return 1;
        }

        defer_ui.revert_search_input();
        if (defer_ui.is_search_input_dirty() || std::string(defer_ui.search_input) != "") {
            std::fprintf(stderr, "[FAIL] Phase 19.5 revert_search_input did not restore committed query.\n");
            return 1;
        }

        // Commit an invalid structured query -> preserves search_input, surfaces active_parsed_query error, 0 matches
        std::snprintf(defer_ui.search_input, sizeof(defer_ui.search_input), "?artist=\"Daft Punk\"|year>=2001");
        defer_ui.commit_search_query();
        if (defer_ui.is_search_input_dirty() ||
            !defer_ui.active_parsed_query.has_error ||
            defer_ui.active_parsed_query.error_pos != 20 ||
            !defer_ui.filtered_track_indices.empty() ||
            std::string(defer_ui.search_input) != "?artist=\"Daft Punk\"|year>=2001") {
            std::fprintf(stderr, "[FAIL] Phase 19.5 committed syntax-error query did not preserve draft / report error.\n");
            return 1;
        }

        // Clear restores full library and clears syntax error
        defer_ui.clear_search_query();
        if (defer_ui.is_search_input_dirty() ||
            defer_ui.active_parsed_query.has_error ||
            std::string(defer_ui.search_input) != "" ||
            std::string(defer_ui.search_query) != "" ||
            defer_ui.filtered_track_indices.size() != full_cnt) {
            std::fprintf(stderr, "[FAIL] Phase 19.5 clear_search_query did not reset draft, error, and filter.\n");
            return 1;
        }

        // Context-menu search_library_artist synchronizes both search_input and search_query cleanly
        const std::string first_artist = defer_ui.all_tracks[0].artist;
        if (!first_artist.empty()) {
            defer_ui.search_library_artist(first_artist);
            if (defer_ui.is_search_input_dirty() ||
                std::string(defer_ui.search_input) != std::string(defer_ui.search_query) ||
                defer_ui.active_parsed_query.has_error ||
                defer_ui.filtered_track_indices.empty()) {
                std::fprintf(stderr, "[FAIL] Phase 19.5 search_library_artist did not sync search_input & search_query.\n");
                return 1;
            }
        }
    }
    std::printf("  [OK] Phase 19.5 Deferred Search Commit & Exact-Offset Structured Query Diagnostics\n");

    // 9. Track W: Cross-Platform UTF-8 <-> UTF-16 Multi-Script File I/O, TagLib, Decoder, Cover Art & M3U8
    {
        const fs::path uni_dir = tmp_dir / xcm::fs_from_utf8("Unicode_Čudna_Кино_夜の曲_밤편지");
        fs::create_directories(uni_dir, ec);
        const std::string uni_wav = xcm::fs_to_utf8(uni_dir / xcm::fs_from_utf8("01_Đorđe_Кино_夜曲_아이유.wav"));
        const std::string uni_cov = xcm::fs_to_utf8(uni_dir / xcm::fs_from_utf8("cover.png"));
        const std::string uni_m3u = xcm::fs_to_utf8(uni_dir / xcm::fs_from_utf8("Плейлист_夜.m3u8"));
        const std::string uni_dbp = xcm::fs_to_utf8(uni_dir / xcm::fs_from_utf8("База_夜.db"));

        if (!write_test_wav_file(uni_wav, 44100, 1600, 124.0f, true) ||
            !write_test_png_2x2(uni_cov)) {
            std::fprintf(stderr, "[FAIL] Track W failed to create multi-script Unicode test files.\n");
            return 1;
        }

        xcm::TrackTagUpdate u_upd{};
        u_upd.field_mask = xcm::OVR_TITLE | xcm::OVR_ARTIST | xcm::OVR_ALBUM;
        u_upd.title      = "Noćni Let (夜の旅)";
        u_upd.artist     = "Đorđe & Кино";
        u_upd.album      = "아이유 — Čudna Šuma";
        std::string u_err;
        if (!xcm::LibraryScanner::write_tags_to_file(uni_wav, u_upd, &u_err)) {
            std::fprintf(stderr, "[FAIL] Track W Unicode TagLib write failed: %s\n", u_err.c_str());
            return 1;
        }

        xcm::DbTrackRecord u_rec{};
        if (!xcm::LibraryScanner::scan_single_file(uni_wav, u_rec, &u_err) ||
            u_rec.title != u_upd.title || u_rec.artist != u_upd.artist || u_rec.album != u_upd.album) {
            std::fprintf(stderr, "[FAIL] Track W Unicode TagLib scan readback mismatch (%s).\n", u_err.c_str());
            return 1;
        }

        xcm::TrackDecoder u_dec;
        float pcm_probe[256]{};
        if (!u_dec.open(uni_wav, 44100) || u_dec.read_stereo_frames(pcm_probe, 128) != 128) {
            std::fprintf(stderr, "[FAIL] Track W Unicode TrackDecoder PCM read failed.\n");
            return 1;
        }

        xcm::CoverArtDecoded u_art{};
        if (!xcm::LibraryScanner::extract_cover_art(uni_wav, 256, u_art, true) || !u_art.ok ||
            u_art.art_uri.rfind("file://", 0) != 0) {
            std::fprintf(stderr, "[FAIL] Track W Unicode folder cover art extraction failed.\n");
            return 1;
        }

        xcm::DatabaseManager u_db;
        if (!u_db.open(uni_dbp) || !u_db.upsert_track(u_rec) || u_db.load_all_tracks().size() != 1) {
            std::fprintf(stderr, "[FAIL] Track W Unicode SQLite WAL database round-trip failed.\n");
            return 1;
        }

        if (!xcm::DatabaseManager::export_m3u8(uni_m3u, {u_rec})) {
            std::fprintf(stderr, "[FAIL] Track W Unicode M3U8 export failed.\n");
            return 1;
        }
        auto imported_uni = xcm::DatabaseManager::import_m3u8(uni_m3u);
        if (imported_uni.size() != 1 || imported_uni[0] != u_rec.filepath) {
            std::fprintf(stderr, "[FAIL] Track W Unicode M3U8 import round-trip failed.\n");
            return 1;
        }

        if (!xcm::path_is_within_directory(u_rec.filepath, xcm::fs_to_utf8(uni_dir))) {
            std::fprintf(stderr, "[FAIL] Track W Unicode path_is_within_directory check failed.\n");
            return 1;
        }
    }
    std::printf("  [OK] Track W Multi-Script UTF-8/UTF-16 I/O (TagLib, Decoder, Cover Art, SQLite WAL & M3U8)\n");
    return 0;
}

} // namespace xcm::test
