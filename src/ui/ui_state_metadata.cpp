#include "ui/ui_state_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <set>
#include <unordered_map>

namespace xcm {

using namespace ui_detail;

// =============================================================================
// Tabbed Metadata Editor Controller (Single & Batch Multi-Track, Phase 7 & 13)
// =============================================================================
void UiState::open_metadata_editor_single(int track_idx) {
    if (track_idx < 0 || track_idx >= static_cast<int>(all_tracks.size())) return;
    open_metadata_editor({track_idx});
}

void UiState::open_metadata_editor(const std::vector<int>& track_indices) {
    replaygain_scanner.stop();
    std::vector<int> valid;
    valid.reserve(track_indices.size());
    std::set<int> seen;
    for (int idx : track_indices) {
        if (idx >= 0 && idx < static_cast<int>(all_tracks.size()) && seen.insert(idx).second) {
            valid.push_back(idx);
        }
    }
    if (valid.empty()) return;

    MetadataEditorState ed{};
    ed.target_track_indices = std::move(valid);
    ed.open_requested       = true;
    ed.is_open              = true;
    ed.all_targets_tracked  = (db_manager != nullptr);
    ed.any_missing_bpm_with_mir = false;

    for (int idx : ed.target_track_indices) {
        const UiTrack& t = all_tracks[idx];
        if (!t.in_library || t.track_id == 0) {
            ed.all_targets_tracked = false;
        }
        if (t.is_remote_only()) {
            ed.is_read_only_remote = true;
        }
        if (!t.is_remote_only() && t.tag_bpm <= 0.0f && t.mir_status == 1 && t.mir_bpm > 0.0f) {
            ed.any_missing_bpm_with_mir = true;
        }
    }
    if (ed.is_read_only_remote) {
        ed.any_missing_bpm_with_mir = false;
    }

    const UiTrack& first = all_tracks[ed.target_track_indices.front()];

    auto fill_str_field = [&](char* dst, size_t dst_sz, uint32_t bit, auto getter) {
        std::string v0 = getter(first);
        bool all_same = true;
        for (size_t i = 1; i < ed.target_track_indices.size(); ++i) {
            if (getter(all_tracks[ed.target_track_indices[i]]) != v0) {
                all_same = false;
                break;
            }
        }
        if (all_same) {
            std::snprintf(dst, dst_sz, "%s", v0.c_str());
        } else {
            dst[0] = '\0';
            ed.multi_value_mask |= bit;
        }
    };

    fill_str_field(ed.title,        sizeof(ed.title),        OVR_TITLE,        [](const UiTrack& t) { return t.title; });
    fill_str_field(ed.artist,       sizeof(ed.artist),       OVR_ARTIST,       [](const UiTrack& t) { return t.artist; });
    fill_str_field(ed.album,        sizeof(ed.album),        OVR_ALBUM,        [](const UiTrack& t) { return t.album; });
    fill_str_field(ed.album_artist, sizeof(ed.album_artist), OVR_ALBUM_ARTIST, [](const UiTrack& t) { return t.album_artist; });
    fill_str_field(ed.genre,        sizeof(ed.genre),        OVR_GENRE,        [](const UiTrack& t) { return t.genre; });
    fill_str_field(ed.composer,     sizeof(ed.composer),     OVR_COMPOSER,     [](const UiTrack& t) { return t.composer; });
    fill_str_field(ed.publisher,    sizeof(ed.publisher),    OVR_PUBLISHER,    [](const UiTrack& t) { return t.publisher; });
    fill_str_field(ed.comment,      sizeof(ed.comment),      OVR_COMMENT,      [](const UiTrack& t) { return t.comment; });

    fill_str_field(ed.year_str, sizeof(ed.year_str), OVR_YEAR, [](const UiTrack& t) {
        return (t.year > 0) ? std::to_string(t.year) : std::string();
    });
    fill_str_field(ed.track_num_str, sizeof(ed.track_num_str), OVR_TRACK_NUM, [](const UiTrack& t) {
        return (t.track_num > 0) ? std::to_string(t.track_num) : std::string();
    });
    fill_str_field(ed.disc_num_str, sizeof(ed.disc_num_str), OVR_DISC_NUM, [](const UiTrack& t) {
        return (t.disc_num > 0) ? std::to_string(t.disc_num) : std::string("1");
    });
    fill_str_field(ed.bpm_str, sizeof(ed.bpm_str), OVR_TAG_BPM, [](const UiTrack& t) {
        if (t.tag_bpm <= 0.0f) return std::string();
        char b[32];
        if (std::fabs(t.tag_bpm - std::round(t.tag_bpm)) < 0.05f) {
            std::snprintf(b, sizeof(b), "%.0f", std::round(t.tag_bpm));
        } else {
            std::snprintf(b, sizeof(b), "%.1f", t.tag_bpm);
        }
        return std::string(b);
    });
    fill_str_field(ed.key_str, sizeof(ed.key_str), OVR_CAMELOT_KEY, [](const UiTrack& t) {
        return std::string(UiState::camelot_key_name(t.camelot_key));
    });
    fill_str_field(ed.track_gain_str, sizeof(ed.track_gain_str), OVR_TRACK_GAIN, [](const UiTrack& t) {
        if (!t.has_track_gain) return std::string();
        char b[32];
        std::snprintf(b, sizeof(b), "%+.2f", t.track_gain_db);
        return std::string(b);
    });
    fill_str_field(ed.album_gain_str, sizeof(ed.album_gain_str), OVR_ALBUM_GAIN, [](const UiTrack& t) {
        if (!t.has_album_gain) return std::string();
        char b[32];
        std::snprintf(b, sizeof(b), "%+.2f", t.album_gain_db);
        return std::string(b);
    });

    ed.rating = first.rating;
    for (size_t i = 1; i < ed.target_track_indices.size(); ++i) {
        if (all_tracks[ed.target_track_indices[i]].rating != ed.rating) {
            ed.rating_multi_value = true;
            break;
        }
    }

    ed.art_dirty = true;
    const bool single_target = (ed.target_track_indices.size() == 1);
    const std::string single_fp = single_target ? first.filepath : std::string();

    metadata_editor = std::move(ed);

    if (single_target) {
        request_editor_art_async(single_fp);
    } else {
        async_worker.cancel_editor_cover();
    }
}

void UiState::metadata_editor_copy_mir_bpm() {
    auto& ed = metadata_editor;
    if (ed.target_track_indices.empty()) return;
    if (ed.is_read_only_remote) {
        ed.error_msg = "Remote LAN peer tracks are read-only (tag editing is limited to local library files).";
        return;
    }

    if (ed.target_track_indices.size() == 1) {
        const UiTrack& t = all_tracks[ed.target_track_indices[0]];
        if (t.mir_status == 1 && t.mir_bpm > 0.0f) {
            if (std::fabs(t.mir_bpm - std::round(t.mir_bpm)) < 0.05f) {
                std::snprintf(ed.bpm_str, sizeof(ed.bpm_str), "%.0f", std::round(t.mir_bpm));
            } else {
                std::snprintf(ed.bpm_str, sizeof(ed.bpm_str), "%.1f", t.mir_bpm);
            }
            ed.dirty_field_mask |= OVR_TAG_BPM;
            ed.multi_value_mask &= ~OVR_TAG_BPM;
            ed.status_msg = "Copied MIR nominal_bpm (" + std::string(ed.bpm_str) + " BPM) into BPM Tag field. Click Save to persist.";
            ed.error_msg.clear();
        } else {
            ed.error_msg = "MIR nominal_bpm is not available yet for this track (run AutoDJ MIR analysis first).";
        }
    } else {
        size_t eligible = 0;
        for (int idx : ed.target_track_indices) {
            if (idx >= 0 && idx < static_cast<int>(all_tracks.size())) {
                const UiTrack& t = all_tracks[idx];
                if (t.tag_bpm <= 0.0f && t.mir_status == 1 && t.mir_bpm > 0.0f) {
                    eligible++;
                }
            }
        }
        if (eligible > 0) {
            ed.copy_mir_bpm_batch_pending = true;
            ed.dirty_field_mask |= OVR_TAG_BPM;
            ed.status_msg = "Queued copying MIR nominal_bpm to BPM Tag for " + std::to_string(eligible) +
                            " track(s) lacking a BPM tag. Click Save to apply.";
            ed.error_msg.clear();
        } else {
            ed.error_msg = "No selected tracks without a BPM tag have completed MIR analysis.";
        }
    }
}

void UiState::metadata_editor_calculate_replaygain(ReplayGainScanMode mode) {
    auto& ed = metadata_editor;
    if (ed.target_track_indices.empty()) {
        ed.error_msg = "No target track(s) selected.";
        return;
    }
    if (ed.is_read_only_remote) {
        ed.error_msg = "ReplayGain calculation & tag writing are limited to local library files.";
        return;
    }

    ed.error_msg.clear();
    std::vector<ReplayGainScanItem> scan_items;

    if (mode == ReplayGainScanMode::TrackOnly) {
        scan_items.reserve(ed.target_track_indices.size());
        for (int idx : ed.target_track_indices) {
            if (idx >= 0 && idx < static_cast<int>(all_tracks.size()) && !all_tracks[idx].filepath.empty()) {
                ReplayGainScanItem item{};
                item.filepath       = all_tracks[idx].filepath;
                item.track_idx      = idx;
                item.album_group_id = 0;
                item.is_target      = true;
                scan_items.push_back(std::move(item));
            }
        }
        if (scan_items.empty()) {
            ed.error_msg = "No valid audio file paths available to analyze for ReplayGain.";
            return;
        }
        ed.status_msg = "Analyzing EBU R128 Track Loudness for " + std::to_string(scan_items.size()) + " track(s)...";
        replaygain_scanner.start_async_scan(scan_items, mode);
        return;
    }

    // AlbumOnly / TrackAndAlbum:
    // Group every selected track strictly with tracks belonging to its OWN album (never pooling
    // distinct albums or untagged tracks into one combined mega-album). For library tracks with a
    // real album tag, automatically include all sibling tracks of that album from the library so
    // Album Loudness always reflects the complete album even when only a subset of its tracks is selected.
    auto same_album_as = [](const UiTrack& a, const UiTrack& b) -> bool {
        const std::string alb_a = DatabaseManager::normalize_for_hash(a.album);
        const std::string alb_b = DatabaseManager::normalize_for_hash(b.album);
        if (alb_a.empty() || alb_a == "unknownalbum" || alb_a != alb_b) {
            return false;
        }
        const std::string aa_a  = DatabaseManager::normalize_for_hash(a.album_artist);
        const std::string aa_b  = DatabaseManager::normalize_for_hash(b.album_artist);
        const std::string own_a = aa_a.empty() ? DatabaseManager::normalize_for_hash(a.artist) : aa_a;
        const std::string own_b = aa_b.empty() ? DatabaseManager::normalize_for_hash(b.artist) : aa_b;
        if (!own_a.empty() && !own_b.empty() && own_a == own_b) {
            return true;
        }
        // Fallback for Various Artists compilations missing ALBUMARTIST: same album tag inside the same directory
        if (aa_a.empty() && aa_b.empty() && !a.filepath.empty() && !b.filepath.empty()) {
            const auto dir_a = fs_from_utf8(a.filepath).parent_path();
            const auto dir_b = fs_from_utf8(b.filepath).parent_path();
            if (!dir_a.empty() && dir_a == dir_b) {
                return true;
            }
        }
        return false;
    };

    std::vector<int> group_rep_idx;
    std::unordered_map<int, size_t> track_idx_to_item_pos;

    for (int tidx : ed.target_track_indices) {
        if (tidx < 0 || tidx >= static_cast<int>(all_tracks.size())) continue;
        const UiTrack& t = all_tracks[tidx];
        if (t.filepath.empty()) continue;

        auto existing_it = track_idx_to_item_pos.find(tidx);
        if (existing_it != track_idx_to_item_pos.end()) {
            scan_items[existing_it->second].is_target = true;
            continue;
        }

        // Check if this track belongs to an already-created album group
        int gid = -1;
        for (int g = 0; g < static_cast<int>(group_rep_idx.size()); ++g) {
            const UiTrack& rep = all_tracks[group_rep_idx[g]];
            if (rep.in_library == t.in_library && same_album_as(rep, t)) {
                gid = g;
                break;
            }
        }

        const bool new_group = (gid < 0);
        if (new_group) {
            gid = static_cast<int>(group_rep_idx.size());
            group_rep_idx.push_back(tidx);
        }

        ReplayGainScanItem target_item{};
        target_item.filepath       = t.filepath;
        target_item.track_idx      = tidx;
        target_item.album_group_id = gid;
        target_item.is_target      = true;
        track_idx_to_item_pos[tidx] = scan_items.size();
        scan_items.push_back(std::move(target_item));

        // When starting a new library album group with a real album tag, pull in all sibling tracks
        // belonging to that exact album so the pooled EBU R128 Album Loudness is complete & exact.
        const std::string norm_alb = DatabaseManager::normalize_for_hash(t.album);
        if (new_group && t.in_library && !norm_alb.empty() && norm_alb != "unknownalbum") {
            for (int cand_idx = 0; cand_idx < static_cast<int>(all_tracks.size()); ++cand_idx) {
                if (cand_idx == tidx) continue;
                if (track_idx_to_item_pos.find(cand_idx) != track_idx_to_item_pos.end()) continue;
                const UiTrack& cand = all_tracks[cand_idx];
                if (!cand.in_library || cand.filepath.empty()) continue;
                if (!same_album_as(t, cand)) continue;

                ReplayGainScanItem sib{};
                sib.filepath       = cand.filepath;
                sib.track_idx      = cand_idx;
                sib.album_group_id = gid;
                sib.is_target      = false; // Promoted to true if cand_idx is also selected in target_track_indices
                track_idx_to_item_pos[cand_idx] = scan_items.size();
                scan_items.push_back(std::move(sib));
            }
        }
    }

    if (scan_items.empty()) {
        ed.error_msg = "No valid audio file paths available to analyze for ReplayGain.";
        return;
    }

    if (group_rep_idx.size() <= 1) {
        ed.status_msg = "Analyzing EBU R128 Album Loudness across " +
                        std::to_string(scan_items.size()) + " track(s)...";
    } else {
        ed.status_msg = "Analyzing EBU R128 Album Loudness independently across " +
                        std::to_string(group_rep_idx.size()) + " albums (" +
                        std::to_string(scan_items.size()) + " tracks)...";
    }
    replaygain_scanner.start_async_scan(scan_items, mode);
}

void UiState::metadata_editor_cancel_replaygain() {
    if (replaygain_scanner.is_scanning()) {
        replaygain_scanner.stop();
        metadata_editor.status_msg = "ReplayGain scan cancelled.";
    }
}

void UiState::poll_replaygain_scanner() {
    ReplayGainBatchResult res{};
    if (!replaygain_scanner.consume_completed(res)) {
        return;
    }

    auto& ed = metadata_editor;
    if (res.cancelled) {
        ed.status_msg = "ReplayGain scan cancelled.";
        return;
    }
    if (res.succeeded_count == 0) {
        std::string err = "ReplayGain scan failed to decode any target audio file.";
        for (const auto& t : res.tracks) {
            if (!t.error_msg.empty()) {
                err = "ReplayGain scan failed: " + t.error_msg;
                break;
            }
        }
        ed.error_msg = err;
        return;
    }

    ed.error_msg.clear();
    const bool is_batch = (ed.target_track_indices.size() > 1);

    if (res.mode == ReplayGainScanMode::TrackOnly || res.mode == ReplayGainScanMode::TrackAndAlbum) {
        ed.calculated_track_gains.clear();
        ed.calculated_track_peaks.clear();

        if (!is_batch && !res.tracks.empty() && res.tracks[0].success) {
            const auto& r = res.tracks[0];
            std::snprintf(ed.track_gain_str, sizeof(ed.track_gain_str), "%+.2f", r.track_gain_db);
            ed.calculated_track_gains[r.track_idx] = r.track_gain_db;
            ed.calculated_track_peaks[r.track_idx] = r.true_peak;
            ed.batch_track_gains_pending           = false;
            ed.dirty_field_mask                   |= OVR_TRACK_GAIN;
            ed.multi_value_mask                   &= ~OVR_TRACK_GAIN;

            char summary[192];
            if (r.valid_loudness) {
                std::snprintf(summary, sizeof(summary),
                              "EBU R128 Track: %.2f LUFS -> %+.2f dB  |  True Peak: %.4f (%+.2f dBTP)",
                              r.integrated_lufs, r.track_gain_db, r.true_peak, r.true_peak_dbtp);
            } else {
                std::snprintf(summary, sizeof(summary),
                              "EBU R128 Track: Silence (< -70 LKFS) -> +0.00 dB  |  True Peak: %.4f",
                              r.true_peak);
            }
            ed.rg_summary_msg = summary;
            ed.status_msg     = "Calculated ReplayGain 2.0 Track Gain. Click Save to persist.";
        } else {
            float min_g = 1e9f, max_g = -1e9f, max_pk = 0.0f;
            size_t ok_n = 0;
            for (const auto& r : res.tracks) {
                if (!r.success || r.track_idx < 0) continue;
                ed.calculated_track_gains[r.track_idx] = r.track_gain_db;
                ed.calculated_track_peaks[r.track_idx] = r.true_peak;
                min_g  = std::min(min_g, r.track_gain_db);
                max_g  = std::max(max_g, r.track_gain_db);
                max_pk = std::max(max_pk, r.true_peak);
                ok_n++;
            }
            if (ok_n > 0) {
                ed.track_gain_str[0]         = '\0';
                ed.batch_track_gains_pending = true;
                ed.dirty_field_mask         |= OVR_TRACK_GAIN;
                ed.multi_value_mask         &= ~OVR_TRACK_GAIN;

                char summary[192];
                std::snprintf(summary, sizeof(summary),
                              "EBU R128 Track (%zu tracks): %+.2f .. %+.2f dB  |  Max True Peak: %.4f (%+.2f dBTP)",
                              ok_n, min_g, max_g, max_pk, ReplayGainScanner::linear_peak_to_dbtp(max_pk));
                ed.rg_summary_msg = summary;
                ed.status_msg     = "Calculated per-track ReplayGain 2.0 for " + std::to_string(ok_n) +
                                    " track(s). Click Save to persist.";
            }
        }
    }

    if (res.mode == ReplayGainScanMode::AlbumOnly || res.mode == ReplayGainScanMode::TrackAndAlbum) {
        ed.calculated_album_gains.clear();
        ed.calculated_album_peaks.clear();

        std::unordered_map<int, const ReplayGainAlbumResult*> group_to_alb;
        for (const auto& alb : res.albums) {
            group_to_alb[alb.album_group_id] = &alb;
        }
        if (group_to_alb.empty()) {
            group_to_alb[res.album.album_group_id] = &res.album;
        }

        std::set<int> target_groups_done;
        size_t updated_targets = 0;
        for (const auto& r : res.tracks) {
            if (!r.is_target || !r.success || r.track_idx < 0) continue;
            auto it_a = group_to_alb.find(r.album_group_id);
            if (it_a == group_to_alb.end() || !it_a->second) continue;
            const ReplayGainAlbumResult& alb = *it_a->second;
            ed.calculated_album_gains[r.track_idx] = alb.album_gain_db;
            ed.calculated_album_peaks[r.track_idx] = alb.album_peak;
            target_groups_done.insert(r.album_group_id);
            updated_targets++;
        }

        if (target_groups_done.size() <= 1) {
            const ReplayGainAlbumResult& alb =
                (!target_groups_done.empty() && group_to_alb.count(*target_groups_done.begin()))
                    ? *group_to_alb[*target_groups_done.begin()]
                    : res.album;
            std::snprintf(ed.album_gain_str, sizeof(ed.album_gain_str), "%+.2f", alb.album_gain_db);
            ed.batch_album_gains_pending = false;
            ed.has_calculated_album_peak = (alb.album_peak > 0.0f);
            ed.calculated_album_peak     = alb.album_peak;
            ed.dirty_field_mask         |= OVR_ALBUM_GAIN;
            ed.multi_value_mask         &= ~OVR_ALBUM_GAIN;

            char summary[192];
            if (alb.valid) {
                std::snprintf(summary, sizeof(summary),
                              "EBU R128 Album (%zu track%s): %.2f LUFS -> %+.2f dB  |  Album Peak: %.4f (%+.2f dBTP)",
                              alb.track_count, (alb.track_count == 1 ? "" : "s"),
                              alb.integrated_lufs, alb.album_gain_db,
                              alb.album_peak, alb.album_peak_dbtp);
            } else {
                std::snprintf(summary, sizeof(summary),
                              "EBU R128 Album (%zu tracks): Silence (< -70 LKFS) -> +0.00 dB",
                              alb.track_count);
            }
            ed.rg_summary_msg = summary;
            ed.status_msg     = "Calculated pooled EBU R128 Album Gain across " +
                                std::to_string(alb.track_count) + " track(s). Click Save to persist.";
        } else {
            // Multiple distinct albums (or untagged singles): each album retains its own exact Album Gain
            float  min_g = 1e9f, max_g = -1e9f, max_pk = 0.0f;
            size_t total_album_tracks = 0;
            for (int gid : target_groups_done) {
                auto it_a = group_to_alb.find(gid);
                if (it_a == group_to_alb.end() || !it_a->second) continue;
                const ReplayGainAlbumResult& alb = *it_a->second;
                min_g  = std::min(min_g, alb.album_gain_db);
                max_g  = std::max(max_g, alb.album_gain_db);
                max_pk = std::max(max_pk, alb.album_peak);
                total_album_tracks += alb.track_count;
            }
            ed.album_gain_str[0]         = '\0';
            ed.batch_album_gains_pending = true;
            ed.has_calculated_album_peak = false;
            ed.calculated_album_peak     = 0.0f;
            ed.dirty_field_mask         |= OVR_ALBUM_GAIN;
            ed.multi_value_mask         &= ~OVR_ALBUM_GAIN;

            char summary[192];
            std::snprintf(summary, sizeof(summary),
                          "EBU R128 Albums (%zu albums, %zu tracks): %+.2f .. %+.2f dB  |  Max Peak: %.4f (%+.2f dBTP)",
                          target_groups_done.size(), total_album_tracks, min_g, max_g,
                          max_pk, ReplayGainScanner::linear_peak_to_dbtp(max_pk));
            ed.rg_summary_msg = summary;
            ed.status_msg     = "Calculated per-album ReplayGain 2.0 across " +
                                std::to_string(target_groups_done.size()) + " albums for " +
                                std::to_string(updated_targets) + " selected track(s). Click Save to persist.";
        }
    }
}

bool UiState::metadata_editor_apply_save(MetadataSaveMode mode) {
    auto& ed = metadata_editor;
    ed.error_msg.clear();
    ed.status_msg.clear();

    if (ed.target_track_indices.empty()) {
        ed.error_msg = "No target track(s) selected.";
        return false;
    }

    if ((mode == MetadataSaveMode::DatabaseOnly || mode == MetadataSaveMode::Both) &&
        (!ed.all_targets_tracked || !db_manager)) {
        ed.error_msg = "Save to Database / Save Both is available exclusively for tracked library files.";
        return false;
    }

    const bool is_batch = (ed.target_track_indices.size() > 1);
    if (ed.is_read_only_remote) {
        if (ed.dirty_field_mask != 0u || ed.copy_mir_bpm_batch_pending ||
            ed.batch_track_gains_pending || ed.batch_album_gains_pending ||
            mode != MetadataSaveMode::DatabaseOnly) {
            ed.error_msg = "Tag editing is disabled for remote LAN peer tracks (local personal rating only).";
            return false;
        }
        if (ed.rating_dirty) {
            for (int tidx : ed.target_track_indices) {
                set_track_rating(tidx, ed.rating);
            }
            ed.rating_dirty = false;
            ed.rating_multi_value = false;
            ed.status_msg = "Saved local personal rating (remote LAN file tags are read-only).";
            library_status_msg = ed.status_msg;
            return true;
        }
        ed.status_msg = "Read-only remote track inspector (no local rating changes).";
        return true;
    }
    uint32_t active_mask = ed.dirty_field_mask;
    if (!is_batch && active_mask == 0u && !ed.rating_dirty &&
        !ed.copy_mir_bpm_batch_pending && !ed.batch_track_gains_pending && !ed.batch_album_gains_pending) {
        if (mode != MetadataSaveMode::DatabaseOnly) {
            const UiTrack& only_t = all_tracks[ed.target_track_indices[0]];
            if (only_t.override_mask != 0u) {
                // Allow flushing existing DB overrides permanently to disk on Write to File / Save Both
                active_mask = only_t.override_mask;
            }
        }
    }
    if (active_mask == 0u && !ed.rating_dirty &&
        !ed.copy_mir_bpm_batch_pending && !ed.batch_track_gains_pending && !ed.batch_album_gains_pending) {
        ed.status_msg = "No fields were modified.";
        return true;
    }

    // Parse and validate numeric / DJ / ReplayGain fields when active
    int parsed_year = 0;
    if (active_mask & OVR_YEAR) {
        std::string ys = trim_str(ed.year_str);
        parsed_year = ys.empty() ? 0 : std::clamp(std::atoi(ys.c_str()), 0, 9999);
    }
    int parsed_track = 0;
    if (active_mask & OVR_TRACK_NUM) {
        std::string ts = trim_str(ed.track_num_str);
        parsed_track = ts.empty() ? 0 : std::clamp(std::atoi(ts.c_str()), 0, 9999);
    }
    int parsed_disc = 1;
    if (active_mask & OVR_DISC_NUM) {
        std::string ds = trim_str(ed.disc_num_str);
        parsed_disc = ds.empty() ? 1 : std::clamp(std::atoi(ds.c_str()), 1, 99);
    }

    bool has_bpm_val = false;
    float parsed_bpm = 0.0f;
    if ((active_mask & OVR_TAG_BPM) && !ed.copy_mir_bpm_batch_pending) {
        if (!parse_optional_float_field(ed.bpm_str, has_bpm_val, parsed_bpm)) {
            ed.error_msg = "Invalid BPM value (enter a number like 124.0 or leave blank to clear).";
            return false;
        }
        if (has_bpm_val && (parsed_bpm < 30.0f || parsed_bpm > 300.0f)) {
            ed.error_msg = "BPM must be between 30 and 300 (or leave blank to clear).";
            return false;
        }
    }

    int parsed_key = -1;
    std::string trimmed_key = trim_str(ed.key_str);
    if (active_mask & OVR_CAMELOT_KEY) {
        if (!trimmed_key.empty()) {
            parsed_key = LibraryScanner::parse_camelot_key_tag(trimmed_key);
            if (parsed_key < 0) {
                ed.error_msg = "Invalid Key (use Camelot e.g. 8A/11B or musical key e.g. Am/C/F#m, or blank to clear).";
                return false;
            }
        }
    }

    bool has_trk_gain = false;
    float parsed_trk_gain = 0.0f;
    if ((active_mask & OVR_TRACK_GAIN) && !ed.batch_track_gains_pending) {
        if (!parse_optional_float_field(ed.track_gain_str, has_trk_gain, parsed_trk_gain)) {
            ed.error_msg = "Invalid Track Gain (dB) value (e.g. -6.42 or leave blank to clear).";
            return false;
        }
        if (has_trk_gain) parsed_trk_gain = std::clamp(parsed_trk_gain, -30.0f, 30.0f);
    }

    bool has_alb_gain = false;
    float parsed_alb_gain = 0.0f;
    if ((active_mask & OVR_ALBUM_GAIN) && !ed.batch_album_gains_pending) {
        if (!parse_optional_float_field(ed.album_gain_str, has_alb_gain, parsed_alb_gain)) {
            ed.error_msg = "Invalid Album Gain (dB) value (e.g. -5.80 or leave blank to clear).";
            return false;
        }
        if (has_alb_gain) parsed_alb_gain = std::clamp(parsed_alb_gain, -30.0f, 30.0f);
    }

    // Ensure background cover/preload worker is not holding file handles open while writing audio tags
    if (mode != MetadataSaveMode::DatabaseOnly) {
        async_worker.wait_idle();
    }

    size_t saved_count = 0;
    std::string first_err;
    bool active_track_updated = false;
    const UiTrack* prev_cur = current_track();
    std::string active_filepath = prev_cur ? prev_cur->filepath : "";

    for (int tidx : ed.target_track_indices) {
        if (tidx < 0 || tidx >= static_cast<int>(all_tracks.size())) continue;
        UiTrack& t = all_tracks[tidx];

        uint32_t per_track_mask = active_mask;
        float track_bpm_to_write = has_bpm_val ? parsed_bpm : 0.0f;
        if (ed.copy_mir_bpm_batch_pending) {
            if (t.tag_bpm <= 0.0f && t.mir_status == 1 && t.mir_bpm > 0.0f) {
                per_track_mask |= OVR_TAG_BPM;
                track_bpm_to_write = t.mir_bpm;
            } else {
                per_track_mask &= ~OVR_TAG_BPM;
            }
        }

        bool  per_has_trk_gain = has_trk_gain;
        float per_trk_gain_db  = parsed_trk_gain;
        bool  per_has_trk_peak = false;
        float per_trk_peak     = 0.0f;
        if (ed.batch_track_gains_pending) {
            auto it_g = ed.calculated_track_gains.find(tidx);
            if (it_g != ed.calculated_track_gains.end()) {
                per_track_mask  |= OVR_TRACK_GAIN;
                per_has_trk_gain = true;
                per_trk_gain_db  = std::clamp(it_g->second, -30.0f, 30.0f);
            } else {
                per_track_mask &= ~OVR_TRACK_GAIN;
            }
        }
        if ((per_track_mask & OVR_TRACK_GAIN) && per_has_trk_gain) {
            auto it_p = ed.calculated_track_peaks.find(tidx);
            if (it_p != ed.calculated_track_peaks.end() && it_p->second > 0.0f) {
                per_has_trk_peak = true;
                per_trk_peak     = it_p->second;
            }
        }

        bool  per_has_alb_gain = has_alb_gain;
        float per_alb_gain_db  = parsed_alb_gain;
        bool  per_has_alb_peak = (has_alb_gain && ed.has_calculated_album_peak);
        float per_alb_peak     = ed.calculated_album_peak;
        if (ed.batch_album_gains_pending) {
            auto it_ag = ed.calculated_album_gains.find(tidx);
            if (it_ag != ed.calculated_album_gains.end()) {
                per_track_mask  |= OVR_ALBUM_GAIN;
                per_has_alb_gain = true;
                per_alb_gain_db  = std::clamp(it_ag->second, -30.0f, 30.0f);
            } else {
                per_track_mask &= ~OVR_ALBUM_GAIN;
            }
        }
        if ((per_track_mask & OVR_ALBUM_GAIN) && per_has_alb_gain) {
            auto it_ap = ed.calculated_album_peaks.find(tidx);
            if (it_ap != ed.calculated_album_peaks.end() && it_ap->second > 0.0f) {
                per_has_alb_peak = true;
                per_alb_peak     = it_ap->second;
            }
        }

        if (mode == MetadataSaveMode::DatabaseOnly) {
            if (per_track_mask != 0u) {
                DbTrackMetadataOverride ovr{};
                ovr.track_id       = t.track_id;
                ovr.override_mask  = per_track_mask;
                ovr.title          = ed.title;
                ovr.artist         = ed.artist;
                ovr.album          = ed.album;
                ovr.album_artist   = ed.album_artist;
                ovr.genre          = ed.genre;
                ovr.composer       = ed.composer;
                ovr.publisher      = ed.publisher;
                ovr.comment        = ed.comment;
                ovr.year           = parsed_year;
                ovr.track_num      = parsed_track;
                ovr.disc_num       = parsed_disc;
                ovr.tag_bpm        = track_bpm_to_write;
                ovr.camelot_key    = (parsed_key >= 0) ? static_cast<uint8_t>(parsed_key) : t.camelot_key;
                ovr.has_album_gain = per_has_alb_gain;
                ovr.album_gain_db  = per_alb_gain_db;
                ovr.has_track_gain = per_has_trk_gain;
                ovr.track_gain_db  = per_trk_gain_db;
                if (!db_manager->save_track_metadata_override(ovr)) {
                    if (first_err.empty()) first_err = "Failed to save database override for: " + t.filename;
                    continue;
                }
            }
            if (ed.rating_dirty || (!is_batch && ed.rating != t.rating)) {
                db_manager->update_track_rating(t.track_id, ed.rating);
            }

            DbTrackRecord refreshed;
            if (db_manager->load_track_by_id(t.track_id, refreshed)) {
                t = db_record_to_ui_track(refreshed, true);
            }
            if (has_cached_active_track &&
                ((t.in_library && t.track_id != 0 && cached_active_track.track_id == t.track_id) ||
                 cached_active_track.filepath == t.filepath)) {
                cached_active_track = t;
            }
            if (t.filepath == active_filepath) active_track_updated = true;
            saved_count++;
        } else {
            // FileOnly or Both: write permanently via TagLib::FileRef::save()
            TrackTagUpdate upd{};
            upd.field_mask     = per_track_mask;
            upd.title          = ed.title;
            upd.artist         = ed.artist;
            upd.album          = ed.album;
            upd.album_artist   = ed.album_artist;
            upd.genre          = ed.genre;
            upd.composer       = ed.composer;
            upd.publisher      = ed.publisher;
            upd.comment        = ed.comment;
            upd.year           = parsed_year;
            upd.track_num      = parsed_track;
            upd.disc_num       = parsed_disc;
            upd.tag_bpm        = track_bpm_to_write;
            upd.has_key_str    = (parsed_key >= 0);
            upd.key_str        = (parsed_key >= 0) ? UiState::camelot_key_name(static_cast<uint8_t>(parsed_key)) : "";
            upd.has_album_gain = per_has_alb_gain;
            upd.album_gain_db  = per_alb_gain_db;
            upd.has_album_peak = per_has_alb_peak;
            upd.album_peak     = per_alb_peak;
            upd.has_track_gain = per_has_trk_gain;
            upd.track_gain_db  = per_trk_gain_db;
            upd.has_track_peak = per_has_trk_peak;
            upd.track_peak     = per_trk_peak;

            // Safely suspend AudioEngine file handle if this file is currently open on Deck A/B
            double saved_pos = 0.0;
            bool was_playing = false;
            bool suspended = audio_engine
                                 ? audio_engine->suspend_file_if_open(t.filepath, saved_pos, was_playing)
                                 : false;

            std::string write_err;
            bool write_ok = true;
            if (per_track_mask != 0u) {
                write_ok = LibraryScanner::write_tags_to_file(t.filepath, upd, &write_err);
            }

            if (!write_ok) {
                if (suspended && audio_engine) {
                    const bool prefer_album = (!shuffle_enabled && !autodj_enabled);
                    audio_engine->resume_file_after_write(
                        t.filepath, saved_pos, was_playing, t.bpm, t.camelot_key,
                        t.duration_sec, t.effective_replaygain_db(prefer_album));
                }
                if (first_err.empty()) first_err = write_err;
                continue;
            }

            // Re-scan updated file for authoritative mtime, file_size, stream properties & written tags
            DbTrackRecord rescanned;
            std::string scan_err;
            if (LibraryScanner::scan_single_file(t.filepath, rescanned, &scan_err)) {
                rescanned.track_id = t.track_id;
                if (t.in_library && db_manager && t.track_id != 0) {
                    db_manager->update_track_after_file_write(rescanned, per_track_mask);
                    if (mode == MetadataSaveMode::Both && (ed.rating_dirty || (!is_batch && ed.rating != t.rating))) {
                        db_manager->update_track_rating(t.track_id, ed.rating);
                    }
                    DbTrackRecord refreshed;
                    if (db_manager->load_track_by_id(t.track_id, refreshed)) {
                        t = db_record_to_ui_track(refreshed, true);
                    }
                } else {
                    // Untracked / external queue item: update in-memory record only (never insert into DB)
                    rescanned.track_id = 0;
                    t = db_record_to_ui_track(rescanned, false);
                }
            }

            if (suspended && audio_engine) {
                const bool prefer_album = (!shuffle_enabled && !autodj_enabled);
                audio_engine->resume_file_after_write(
                    t.filepath, saved_pos, was_playing, t.bpm, t.camelot_key,
                    t.duration_sec, t.effective_replaygain_db(prefer_album));
                if (const PlannerTrackNode* pn = autodj_planner.find_node(t.track_id)) {
                    audio_engine->set_deck_a_beat_grid(t.bpm, pn->beat_timestamps, pn->is_downbeat);
                }
            }
            if (has_cached_active_track &&
                ((t.in_library && t.track_id != 0 && cached_active_track.track_id == t.track_id) ||
                 cached_active_track.filepath == t.filepath)) {
                cached_active_track = t;
            }
            if (t.filepath == active_filepath) active_track_updated = true;
            saved_count++;
        }
    }

    if (db_manager) {
        history_records = db_manager->load_play_history(200);
    }
    rebuild_library_filters();
    rebuild_autodj_planner_pool();
    sync_active_replaygain();

    if (active_track_updated) {
        if (const UiTrack* cur = current_track()) {
            request_cover_art_async(cur->filepath);
            if (audio_engine) {
                const PlannerTrackNode* pn = autodj_planner.find_node(cur->track_id);
                if (pn) {
                    audio_engine->set_deck_a_beat_grid(pn->nominal_bpm, pn->beat_timestamps, pn->is_downbeat);
                }
            }
        }
    }

    // Re-sync editor dirty flags, MIR BPM eligibility & ReplayGain batch buffers
    ed.dirty_field_mask           = 0;
    ed.rating_dirty               = false;
    ed.copy_mir_bpm_batch_pending = false;
    ed.batch_track_gains_pending  = false;
    ed.calculated_track_gains.clear();
    ed.calculated_track_peaks.clear();
    ed.batch_album_gains_pending  = false;
    ed.calculated_album_gains.clear();
    ed.calculated_album_peaks.clear();
    ed.has_calculated_album_peak  = false;
    ed.calculated_album_peak      = 0.0f;
    ed.any_missing_bpm_with_mir   = false;
    for (int idx : ed.target_track_indices) {
        if (idx >= 0 && idx < static_cast<int>(all_tracks.size())) {
            const UiTrack& t = all_tracks[idx];
            if (t.tag_bpm <= 0.0f && t.mir_status == 1 && t.mir_bpm > 0.0f) {
                ed.any_missing_bpm_with_mir = true;
            }
        }
    }

    if (!first_err.empty()) {
        ed.error_msg = first_err;
        if (saved_count > 0) {
            ed.status_msg = "Updated " + std::to_string(saved_count) + " track(s) before error.";
        }
        return false;
    }

    const char* mode_lbl = (mode == MetadataSaveMode::DatabaseOnly) ? "Database (override)"
                         : (mode == MetadataSaveMode::FileOnly)     ? "Audio File(s)"
                                                                    : "File(s) & Database";
    ed.status_msg = "Saved metadata to " + std::string(mode_lbl) + " for " +
                    std::to_string(saved_count) + " track(s).";
    library_status_msg = ed.status_msg;
    return true;
}

bool UiState::metadata_editor_clear_db_overrides() {
    auto& ed = metadata_editor;
    if (ed.is_read_only_remote || !db_manager || !ed.all_targets_tracked || ed.target_track_indices.empty()) {
        return false;
    }
    for (int tidx : ed.target_track_indices) {
        if (tidx < 0 || tidx >= static_cast<int>(all_tracks.size())) continue;
        UiTrack& t = all_tracks[tidx];
        if (t.in_library && t.track_id != 0) {
            db_manager->clear_track_metadata_override(t.track_id, 0xFFFFFFFFu);
            DbTrackRecord refreshed;
            if (db_manager->load_track_by_id(t.track_id, refreshed)) {
                t = db_record_to_ui_track(refreshed, true);
                if (has_cached_active_track && cached_active_track.track_id == t.track_id) {
                    cached_active_track = t;
                }
            }
        }
    }
    rebuild_library_filters();
    rebuild_autodj_planner_pool();
    sync_active_replaygain();
    std::vector<int> targets = ed.target_track_indices;
    open_metadata_editor(targets);
    metadata_editor.open_requested = false; // Already open
    metadata_editor.status_msg = "Cleared DB metadata overrides; reverted to on-disk file tags.";
    return true;
}

} // namespace xcm
