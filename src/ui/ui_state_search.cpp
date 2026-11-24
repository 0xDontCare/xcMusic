#include "ui/ui_state.hpp"
#include "ui/ui_state_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>

namespace xcm {

using namespace ui_detail;

void UiState::search_library_artist(const std::string& artist) {
    if (artist.empty()) return;
    std::string q = "?artist=\"" + escape_query_quoted(artist) + "\"";
    std::snprintf(search_query, sizeof(search_query), "%s", q.c_str());
    reset_library_filter_selections();
    rebuild_library_filters();
    workspace_tab = WorkspaceTab::MediaLibrary;
    library_nav   = LibraryNavNode::LocalMedia;
}

void UiState::search_library_album(const std::string& album) {
    if (album.empty()) return;
    std::string q = "?album=\"" + escape_query_quoted(album) + "\"";
    std::snprintf(search_query, sizeof(search_query), "%s", q.c_str());
    reset_library_filter_selections();
    rebuild_library_filters();
    workspace_tab = WorkspaceTab::MediaLibrary;
    library_nav   = LibraryNavNode::LocalMedia;
}

// =============================================================================
// Focused Structured Query Search Engine (Phase 7)
// Supports ?artist="Name"&album="Title", ?genre="...", ?year="...", ?composer="...", ?bpm="..."
// evaluated left-to-right with case-insensitive exact field matching, or free-text search.
// =============================================================================
ParsedSearchQuery UiState::parse_search_query(const std::string& raw_query) {
    ParsedSearchQuery res;
    std::string trimmed = trim_str(raw_query);
    if (trimmed.empty()) {
        return res;
    }

    if (trimmed[0] != '?') {
        res.is_structured = false;
        res.free_text     = trimmed;
        return res;
    }

    res.is_structured = true;
    size_t i = 1; // Skip leading '?'
    const size_t n = trimmed.size();

    while (i < n) {
        while (i < n && (std::isspace(static_cast<unsigned char>(trimmed[i])) || trimmed[i] == '&' || trimmed[i] == '?')) {
            ++i;
        }
        if (i >= n) break;

        size_t key_start = i;
        while (i < n && trimmed[i] != '=' && trimmed[i] != '&') {
            ++i;
        }
        std::string field_raw = trimmed.substr(key_start, i - key_start);
        std::string field_key = lower_strip_key(field_raw);

        if (i >= n || trimmed[i] != '=') {
            if (!field_key.empty()) {
                res.clauses.push_back({field_key, ""});
            }
            if (i < n && trimmed[i] == '&') ++i;
            continue;
        }

        ++i; // Consume '='
        while (i < n && std::isspace(static_cast<unsigned char>(trimmed[i]))) ++i;

        std::string val;
        if (i < n && (trimmed[i] == '"' || trimmed[i] == '\'')) {
            char quote = trimmed[i++];
            while (i < n) {
                if (trimmed[i] == '\\' && i + 1 < n) {
                    val.push_back(trimmed[i + 1]);
                    i += 2;
                    continue;
                }
                if (trimmed[i] == quote) {
                    ++i;
                    break;
                }
                val.push_back(trimmed[i++]);
            }
            while (i < n && std::isspace(static_cast<unsigned char>(trimmed[i]))) ++i;
            if (i < n && trimmed[i] == '&') ++i;
        } else {
            size_t val_start = i;
            while (i < n && trimmed[i] != '&') {
                ++i;
            }
            val = trim_str(trimmed.substr(val_start, i - val_start));
            if (i < n && trimmed[i] == '&') ++i;
        }

        if (!field_key.empty()) {
            res.clauses.push_back({std::move(field_key), std::move(val)});
        }
    }

    return res;
}

bool UiState::matches_search_query(const UiTrack& t, const ParsedSearchQuery& parsed) {
    if (!parsed.is_structured) {
        if (parsed.free_text.empty()) return true;
        const std::string& q = parsed.free_text;
        return contains_case_insensitive(t.title, q) ||
               contains_case_insensitive(t.artist, q) ||
               contains_case_insensitive(t.album, q) ||
               contains_case_insensitive(t.genre, q) ||
               contains_case_insensitive(t.album_artist, q) ||
               contains_case_insensitive(t.composer, q) ||
               contains_case_insensitive(t.publisher, q) ||
               contains_case_insensitive(t.comment, q) ||
               contains_case_insensitive(t.filename, q);
    }

    if (parsed.clauses.empty()) {
        return true;
    }

    for (const auto& cl : parsed.clauses) {
        const std::string& f = cl.field;
        const std::string& v = cl.value;
        bool ok = false;

        if (f == "artist") {
            ok = equals_case_insensitive(t.artist, v);
        } else if (f == "album") {
            ok = equals_case_insensitive(t.album, v);
        } else if (f == "title") {
            ok = equals_case_insensitive(t.title, v);
        } else if (f == "genre") {
            ok = equals_case_insensitive(t.genre, v);
        } else if (f == "albumartist") {
            ok = equals_case_insensitive(t.album_artist, v);
        } else if (f == "composer") {
            ok = equals_case_insensitive(t.composer, v);
        } else if (f == "publisher" || f == "label") {
            ok = equals_case_insensitive(t.publisher, v);
        } else if (f == "comment") {
            ok = equals_case_insensitive(t.comment, v);
        } else if (f == "year" || f == "date") {
            std::string ys = (t.year > 0) ? std::to_string(t.year) : "";
            ok = equals_case_insensitive(ys, v);
        } else if (f == "track" || f == "tracknum" || f == "tracknumber") {
            ok = (t.track_num == std::atoi(v.c_str()) && !v.empty());
        } else if (f == "disc" || f == "discnum" || f == "discnumber") {
            ok = (t.disc_num == std::atoi(v.c_str()) && !v.empty());
        } else if (f == "rating") {
            ok = (!v.empty() && t.rating == std::atoi(v.c_str()));
        } else if (f == "bpm") {
            char* end_p = nullptr;
            float q_bpm = std::strtof(v.c_str(), &end_p);
            if (end_p != v.c_str() && std::isfinite(q_bpm)) {
                const bool has_decimal = (v.find('.') != std::string::npos);
                const float tol = has_decimal ? 0.06f : 0.50f;
                ok = (std::fabs(t.bpm - q_bpm) <= tol);
            }
        } else if (f == "key" || f == "camelot" || f == "initialkey") {
            int parsed_k = LibraryScanner::parse_camelot_key_tag(v);
            if (parsed_k >= 0) {
                ok = (t.camelot_key == static_cast<uint8_t>(parsed_k));
            } else {
                ok = equals_case_insensitive(UiState::camelot_key_name(t.camelot_key), v);
            }
        } else if (f == "type" || f == "codec") {
            ok = equals_case_insensitive(t.codec_type, v);
        } else if (f == "ext" || f == "extension") {
            std::string norm_v = v;
            if (!norm_v.empty() && norm_v[0] != '.') norm_v.insert(norm_v.begin(), '.');
            ok = equals_case_insensitive(t.extension, norm_v);
        } else if (f == "filename") {
            ok = equals_case_insensitive(t.filename, v);
        } else if (f == "filepath" || f == "path") {
            ok = equals_case_insensitive(t.filepath, v);
        } else {
            ok = false;
        }

        if (!ok) {
            return false;
        }
    }
    return true;
}

bool UiState::matches_search_query(const UiTrack& track, const std::string& raw_query) {
    return matches_search_query(track, parse_search_query(raw_query));
}

bool UiState::is_artist_selected(int idx) const {
    if (idx < 0 || idx >= static_cast<int>(artist_filters.size())) return false;
    if (idx < static_cast<int>(selected_artist_mask.size())) {
        return selected_artist_mask[idx] != 0;
    }
    return selected_artist_idx == idx;
}

bool UiState::is_album_selected(int idx) const {
    if (idx < 0 || idx >= static_cast<int>(album_filters.size())) return false;
    if (idx < static_cast<int>(selected_album_mask.size())) {
        return selected_album_mask[idx] != 0;
    }
    return selected_album_idx == idx;
}

bool UiState::is_library_row_selected(int row) const {
    if (row < 0 || row >= static_cast<int>(filtered_track_indices.size())) return false;
    if (row < static_cast<int>(selected_library_mask.size())) {
        return selected_library_mask[row] != 0;
    }
    return selected_library_row == row;
}

void UiState::select_library_row(int row, bool ctrl_held, bool shift_held) {
    const int n = static_cast<int>(filtered_track_indices.size());
    if (row < 0 || row >= n) return;
    if (static_cast<int>(selected_library_mask.size()) != n) {
        selected_library_mask.assign(static_cast<size_t>(n), 0);
    }

    if (shift_held) {
        int anchor = std::clamp(last_clicked_library_row, 0, n - 1);
        if (!ctrl_held) {
            std::fill(selected_library_mask.begin(), selected_library_mask.end(), 0);
        }
        int lo = std::min(anchor, row);
        int hi = std::max(anchor, row);
        for (int r = lo; r <= hi; ++r) {
            selected_library_mask[r] = 1;
        }
        selected_library_row = row;
    } else if (ctrl_held) {
        selected_library_mask[row] = (selected_library_mask[row] == 0) ? 1 : 0;
        last_clicked_library_row   = row;
        selected_library_row       = row;
    } else {
        std::fill(selected_library_mask.begin(), selected_library_mask.end(), 0);
        selected_library_mask[row] = 1;
        last_clicked_library_row   = row;
        selected_library_row       = row;
    }
}

std::vector<int> UiState::get_selected_library_track_indices() const {
    std::vector<int> out;
    const int n = static_cast<int>(filtered_track_indices.size());
    if (static_cast<int>(selected_library_mask.size()) == n) {
        for (int r = 0; r < n; ++r) {
            if (selected_library_mask[r] != 0) {
                out.push_back(filtered_track_indices[r]);
            }
        }
    }
    if (out.empty() && selected_library_row >= 0 && selected_library_row < n) {
        out.push_back(filtered_track_indices[selected_library_row]);
    }
    return out;
}

void UiState::library_select_all() {
    selected_library_mask.assign(filtered_track_indices.size(), 1);
    if (!filtered_track_indices.empty()) {
        selected_library_row = std::clamp(selected_library_row, 0, static_cast<int>(filtered_track_indices.size()) - 1);
    }
}

void UiState::play_filtered_tracks_from_row(int row) {
    if (filtered_track_indices.empty()) return;
    int target = std::clamp(row, 0, static_cast<int>(filtered_track_indices.size()) - 1);
    queue_track_indices     = filtered_track_indices;
    has_cached_active_track = false;
    active_queue_pos        = target;
    selected_queue_pos      = target;
    last_clicked_queue_pos  = target;
    selected_queue_mask.assign(queue_track_indices.size(), 0);
    selected_queue_mask[target] = 1;
    mark_queue_dirty();
    reset_shuffle_history();
    rebuild_autodj_planner_pool();
    load_active_queue_track(true);
}

void UiState::reset_library_filter_selections() {
    selected_artist_idx     = 0;
    selected_album_idx      = 0;
    last_clicked_artist_idx = 0;
    last_clicked_album_idx  = 0;
    selected_artist_mask.assign(artist_filters.size(), 0);
    if (!selected_artist_mask.empty()) selected_artist_mask[0] = 1;
    selected_album_mask.assign(album_filters.size(), 0);
    if (!selected_album_mask.empty()) selected_album_mask[0] = 1;
}

void UiState::select_artist_item(int idx, bool ctrl_held, bool shift_held) {
    if (idx < 0 || idx >= static_cast<int>(artist_filters.size())) return;
    if (selected_artist_mask.size() != artist_filters.size()) {
        selected_artist_mask.assign(artist_filters.size(), 0);
        if (!selected_artist_mask.empty()) selected_artist_mask[0] = 1;
    }

    if (idx == 0) {
        std::fill(selected_artist_mask.begin(), selected_artist_mask.end(), 0);
        selected_artist_mask[0] = 1;
        selected_artist_idx     = 0;
        last_clicked_artist_idx = 0;
        selected_album_idx      = 0;
        last_clicked_album_idx  = 0;
        selected_album_mask.clear();
        rebuild_library_filters();
        return;
    }

    if (shift_held) {
        int anchor = (last_clicked_artist_idx > 0 &&
                      last_clicked_artist_idx < static_cast<int>(artist_filters.size()))
                         ? last_clicked_artist_idx
                         : idx;
        if (!ctrl_held) {
            std::fill(selected_artist_mask.begin(), selected_artist_mask.end(), 0);
        }
        selected_artist_mask[0] = 0;
        int lo = std::max(1, std::min(anchor, idx));
        int hi = std::min(static_cast<int>(artist_filters.size()) - 1, std::max(anchor, idx));
        for (int k = lo; k <= hi; ++k) {
            selected_artist_mask[k] = 1;
        }
    } else if (ctrl_held) {
        selected_artist_mask[0] = 0;
        selected_artist_mask[idx] = (selected_artist_mask[idx] == 0) ? 1 : 0;
        last_clicked_artist_idx = idx;
    } else {
        std::fill(selected_artist_mask.begin(), selected_artist_mask.end(), 0);
        selected_artist_mask[idx] = 1;
        last_clicked_artist_idx   = idx;
        selected_album_idx     = 0;
        last_clicked_album_idx = 0;
        selected_album_mask.clear();
    }

    int first_sel = 0;
    for (int i = 1; i < static_cast<int>(selected_artist_mask.size()); ++i) {
        if (selected_artist_mask[i] != 0) {
            first_sel = i;
            break;
        }
    }
    if (first_sel == 0) {
        selected_artist_mask[0] = 1;
    }
    selected_artist_idx = first_sel;

    rebuild_library_filters();
}

void UiState::select_album_item(int idx, bool ctrl_held, bool shift_held) {
    if (idx < 0 || idx >= static_cast<int>(album_filters.size())) return;
    if (selected_album_mask.size() != album_filters.size()) {
        selected_album_mask.assign(album_filters.size(), 0);
        if (!selected_album_mask.empty()) selected_album_mask[0] = 1;
    }

    if (idx == 0) {
        std::fill(selected_album_mask.begin(), selected_album_mask.end(), 0);
        selected_album_mask[0] = 1;
        selected_album_idx     = 0;
        last_clicked_album_idx = 0;
        rebuild_library_filters();
        return;
    }

    if (shift_held) {
        int anchor = (last_clicked_album_idx > 0 &&
                      last_clicked_album_idx < static_cast<int>(album_filters.size()))
                         ? last_clicked_album_idx
                         : idx;
        if (!ctrl_held) {
            std::fill(selected_album_mask.begin(), selected_album_mask.end(), 0);
        }
        selected_album_mask[0] = 0;
        int lo = std::max(1, std::min(anchor, idx));
        int hi = std::min(static_cast<int>(album_filters.size()) - 1, std::max(anchor, idx));
        for (int k = lo; k <= hi; ++k) {
            selected_album_mask[k] = 1;
        }
    } else if (ctrl_held) {
        selected_album_mask[0] = 0;
        selected_album_mask[idx] = (selected_album_mask[idx] == 0) ? 1 : 0;
        last_clicked_album_idx = idx;
    } else {
        std::fill(selected_album_mask.begin(), selected_album_mask.end(), 0);
        selected_album_mask[idx] = 1;
        last_clicked_album_idx   = idx;
    }

    int first_sel = 0;
    for (int i = 1; i < static_cast<int>(selected_album_mask.size()); ++i) {
        if (selected_album_mask[i] != 0) {
            first_sel = i;
            break;
        }
    }
    if (first_sel == 0) {
        selected_album_mask[0] = 1;
    }
    selected_album_idx = first_sel;

    rebuild_library_filters();
}

std::vector<int> UiState::get_tracks_for_artist_selection() const {
    const ParsedSearchQuery parsed_q = parse_search_query(search_query);
    std::set<std::string> active_artists;
    if (selected_artist_mask.size() == artist_filters.size() &&
        !selected_artist_mask.empty() && selected_artist_mask[0] == 0) {
        for (size_t i = 1; i < artist_filters.size(); ++i) {
            if (selected_artist_mask[i] != 0) {
                active_artists.insert(artist_filters[i].artist);
            }
        }
    } else if (selected_artist_idx > 0 && selected_artist_idx < static_cast<int>(artist_filters.size())) {
        active_artists.insert(artist_filters[selected_artist_idx].artist);
    }

    std::vector<int> out;
    for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
        const auto& t = all_tracks[i];
        if (!t.in_library) continue;
        bool matches_q = matches_search_query(t, parsed_q);
        bool matches_artist = active_artists.empty() || (active_artists.count(t.artist) > 0);
        if (matches_q && matches_artist) {
            out.push_back(i);
        }
    }
    return out;
}

std::vector<int> UiState::get_tracks_for_album_selection() const {
    return filtered_track_indices;
}

void UiState::sort_artist_filters() {
    if (artist_filters.size() <= 2) return;

    std::set<std::string> sel_names;
    for (size_t i = 1; i < artist_filters.size() && i < selected_artist_mask.size(); ++i) {
        if (selected_artist_mask[i] != 0) {
            sel_names.insert(artist_filters[i].artist);
        }
    }

    const int col = artist_sort_col;
    const bool asc = artist_sort_ascending;
    std::stable_sort(artist_filters.begin() + 1, artist_filters.end(),
                     [col, asc](const ArtistFilterRow& a, const ArtistFilterRow& b) {
                         int cmp = 0;
                         switch (col) {
                             case ART_COL_ARTIST: cmp = compare_case_insensitive(a.artist, b.artist); break;
                             case ART_COL_ALBUMS: cmp = (a.album_count < b.album_count) ? -1 : (a.album_count > b.album_count ? 1 : 0); break;
                             case ART_COL_TRACKS: cmp = (a.track_count < b.track_count) ? -1 : (a.track_count > b.track_count ? 1 : 0); break;
                             case ART_COL_SIZE:   cmp = (a.total_size_bytes < b.total_size_bytes) ? -1 : (a.total_size_bytes > b.total_size_bytes ? 1 : 0); break;
                             case ART_COL_LENGTH: cmp = (a.total_duration_sec < b.total_duration_sec) ? -1 : (a.total_duration_sec > b.total_duration_sec ? 1 : 0); break;
                             default: break;
                         }
                         if (cmp == 0) cmp = compare_case_insensitive(a.artist, b.artist);
                         return asc ? (cmp < 0) : (cmp > 0);
                     });

    if (!sel_names.empty()) {
        selected_artist_mask.assign(artist_filters.size(), 0);
        int first = 0;
        for (int i = 1; i < static_cast<int>(artist_filters.size()); ++i) {
            if (sel_names.count(artist_filters[i].artist) > 0) {
                selected_artist_mask[i] = 1;
                if (first == 0) first = i;
            }
        }
        if (first == 0) selected_artist_mask[0] = 1;
        selected_artist_idx     = first;
        last_clicked_artist_idx = first;
    }
}

void UiState::sort_album_filters() {
    if (album_filters.size() <= 2) return;

    std::set<std::string> sel_keys;
    for (size_t i = 1; i < album_filters.size() && i < selected_album_mask.size(); ++i) {
        if (selected_album_mask[i] != 0) {
            sel_keys.insert(album_filters[i].key);
        }
    }

    const int col = album_sort_col;
    const bool asc = album_sort_ascending;
    std::stable_sort(album_filters.begin() + 1, album_filters.end(),
                     [col, asc](const AlbumFilterRow& a, const AlbumFilterRow& b) {
                         int cmp = 0;
                         switch (col) {
                             case ALB_COL_ALBUM:      cmp = compare_case_insensitive(a.album, b.album); break;
                             case ALB_COL_YEAR:       cmp = (a.year < b.year) ? -1 : (a.year > b.year ? 1 : 0); break;
                             case ALB_COL_TRACKS:     cmp = (a.track_count < b.track_count) ? -1 : (a.track_count > b.track_count ? 1 : 0); break;
                             case ALB_COL_ALBUM_GAIN: cmp = compare_optional_float(a.has_album_gain, a.album_gain_db, b.has_album_gain, b.album_gain_db); break;
                             case ALB_COL_SIZE:       cmp = (a.total_size_bytes < b.total_size_bytes) ? -1 : (a.total_size_bytes > b.total_size_bytes ? 1 : 0); break;
                             case ALB_COL_LENGTH:     cmp = (a.total_duration_sec < b.total_duration_sec) ? -1 : (a.total_duration_sec > b.total_duration_sec ? 1 : 0); break;
                             default: break;
                         }
                         if (cmp == 0) cmp = compare_case_insensitive(a.album, b.album);
                         return asc ? (cmp < 0) : (cmp > 0);
                     });

    if (!sel_keys.empty()) {
        selected_album_mask.assign(album_filters.size(), 0);
        int first = 0;
        for (int i = 1; i < static_cast<int>(album_filters.size()); ++i) {
            if (sel_keys.count(album_filters[i].key) > 0) {
                selected_album_mask[i] = 1;
                if (first == 0) first = i;
            }
        }
        if (first == 0) selected_album_mask[0] = 1;
        selected_album_idx     = first;
        last_clicked_album_idx = first;
    }
}

void UiState::apply_artist_column_sort(int col_id, bool ascending) {
    if (col_id < 0 || col_id >= ART_COL_COUNT) return;
    artist_sort_col       = col_id;
    artist_sort_ascending = ascending;
    artists_table_layout.sort_col_id    = col_id;
    artists_table_layout.sort_ascending = ascending;
    mark_session_dirty();
    sort_artist_filters();
}

void UiState::apply_album_column_sort(int col_id, bool ascending) {
    if (col_id < 0 || col_id >= ALB_COL_COUNT) return;
    album_sort_col       = col_id;
    album_sort_ascending = ascending;
    albums_table_layout.sort_col_id    = col_id;
    albums_table_layout.sort_ascending = ascending;
    mark_session_dirty();
    sort_album_filters();
}

void UiState::rebuild_library_filters() {
    const ParsedSearchQuery parsed_q = parse_search_query(search_query);

    std::set<std::string> prev_selected_artists;
    if (selected_artist_mask.size() == artist_filters.size() &&
        !selected_artist_mask.empty() && selected_artist_mask[0] == 0) {
        for (size_t i = 1; i < artist_filters.size(); ++i) {
            if (selected_artist_mask[i] != 0) {
                prev_selected_artists.insert(artist_filters[i].artist);
            }
        }
    } else if (selected_artist_idx > 0 && selected_artist_idx < static_cast<int>(artist_filters.size())) {
        prev_selected_artists.insert(artist_filters[selected_artist_idx].artist);
    }

    std::set<std::string> prev_selected_albums;
    if (selected_album_mask.size() == album_filters.size() &&
        !selected_album_mask.empty() && selected_album_mask[0] == 0) {
        for (size_t i = 1; i < album_filters.size(); ++i) {
            if (selected_album_mask[i] != 0) {
                prev_selected_albums.insert(album_filters[i].key);
            }
        }
    } else if (selected_album_idx > 0 && selected_album_idx < static_cast<int>(album_filters.size())) {
        prev_selected_albums.insert(album_filters[selected_album_idx].key);
    }

    struct ArtistAgg {
        std::set<std::string> albums;
        int      track_count        = 0;
        uint64_t total_size_bytes   = 0;
        double   total_duration_sec = 0.0;
    };
    std::map<std::string, ArtistAgg> artist_aggs;
    std::set<std::string> all_unique_albums;
    int      total_search_tracks = 0;
    uint64_t total_search_bytes  = 0;
    double   total_search_dur    = 0.0;

    for (const auto& t : all_tracks) {
        if (!t.in_library) continue;
        if (matches_search_query(t, parsed_q)) {
            std::string akey = make_album_group_key(t.album, t.year);
            auto& agg = artist_aggs[t.artist];
            agg.albums.insert(akey);
            agg.track_count++;
            agg.total_size_bytes   += t.file_size_bytes;
            agg.total_duration_sec += t.duration_sec;

            all_unique_albums.insert(akey);
            total_search_tracks++;
            total_search_bytes += t.file_size_bytes;
            total_search_dur   += t.duration_sec;
        }
    }

    artist_filters.clear();
    ArtistFilterRow all_art_row{};
    all_art_row.artist             = "All Artists";
    all_art_row.album_count        = static_cast<int>(all_unique_albums.size());
    all_art_row.track_count        = total_search_tracks;
    all_art_row.total_size_bytes   = total_search_bytes;
    all_art_row.total_duration_sec = total_search_dur;
    all_art_row.is_all_row         = true;
    artist_filters.push_back(std::move(all_art_row));

    for (const auto& kv : artist_aggs) {
        ArtistFilterRow row{};
        row.artist             = kv.first;
        row.album_count        = static_cast<int>(kv.second.albums.size());
        row.track_count        = kv.second.track_count;
        row.total_size_bytes   = kv.second.total_size_bytes;
        row.total_duration_sec = kv.second.total_duration_sec;
        row.is_all_row         = false;
        artist_filters.push_back(std::move(row));
    }

    selected_artist_mask.assign(artist_filters.size(), 0);
    sort_artist_filters();

    std::set<std::string> active_artists;
    int first_artist_idx = 0;
    for (int i = 1; i < static_cast<int>(artist_filters.size()); ++i) {
        if (prev_selected_artists.count(artist_filters[i].artist) > 0) {
            selected_artist_mask[i] = 1;
            active_artists.insert(artist_filters[i].artist);
            if (first_artist_idx == 0) first_artist_idx = i;
        }
    }
    if (first_artist_idx == 0) {
        selected_artist_mask[0] = 1;
        selected_artist_idx     = 0;
        last_clicked_artist_idx = 0;
    } else {
        selected_artist_idx = first_artist_idx;
        if (last_clicked_artist_idx >= static_cast<int>(artist_filters.size())) {
            last_clicked_artist_idx = first_artist_idx;
        }
    }

    std::map<std::string, AlbumFilterRow> album_aggs;
    int      total_art_tracks = 0;
    uint64_t total_art_bytes  = 0;
    double   total_art_dur    = 0.0;

    for (const auto& t : all_tracks) {
        if (!t.in_library) continue;
        bool matches_q = matches_search_query(t, parsed_q);
        bool matches_artist = active_artists.empty() || (active_artists.count(t.artist) > 0);
        if (matches_q && matches_artist) {
            std::string akey = make_album_group_key(t.album, t.year);
            auto& row = album_aggs[akey];
            if (row.key.empty()) {
                row.key   = akey;
                row.album = t.album;
                row.year  = t.year;
            }
            row.track_count++;
            row.total_size_bytes   += t.file_size_bytes;
            row.total_duration_sec += t.duration_sec;
            if (t.has_album_gain && !row.has_album_gain) {
                row.has_album_gain = true;
                row.album_gain_db  = t.album_gain_db;
            }
            total_art_tracks++;
            total_art_bytes += t.file_size_bytes;
            total_art_dur   += t.duration_sec;
        }
    }

    album_filters.clear();
    AlbumFilterRow all_alb_row{};
    all_alb_row.key                = "";
    all_alb_row.album              = "All Albums";
    all_alb_row.year               = 0;
    all_alb_row.track_count        = total_art_tracks;
    all_alb_row.has_album_gain     = false;
    all_alb_row.total_size_bytes   = total_art_bytes;
    all_alb_row.total_duration_sec = total_art_dur;
    all_alb_row.is_all_row         = true;
    album_filters.push_back(std::move(all_alb_row));

    for (auto& kv : album_aggs) {
        album_filters.push_back(std::move(kv.second));
    }

    selected_album_mask.assign(album_filters.size(), 0);
    sort_album_filters();

    std::set<std::string> active_albums;
    int first_album_idx = 0;
    for (int i = 1; i < static_cast<int>(album_filters.size()); ++i) {
        if (prev_selected_albums.count(album_filters[i].key) > 0) {
            selected_album_mask[i] = 1;
            active_albums.insert(album_filters[i].key);
            if (first_album_idx == 0) first_album_idx = i;
        }
    }
    if (first_album_idx == 0) {
        selected_album_mask[0] = 1;
        selected_album_idx     = 0;
        last_clicked_album_idx = 0;
    } else {
        selected_album_idx = first_album_idx;
        if (last_clicked_album_idx >= static_cast<int>(album_filters.size())) {
            last_clicked_album_idx = first_album_idx;
        }
    }

    filtered_track_indices.clear();
    for (int i = 0; i < static_cast<int>(all_tracks.size()); ++i) {
        const auto& t = all_tracks[i];
        if (!t.in_library) continue;
        bool matches_q      = matches_search_query(t, parsed_q);
        bool matches_artist = active_artists.empty() || (active_artists.count(t.artist) > 0);
        std::string akey    = make_album_group_key(t.album, t.year);
        bool matches_album  = active_albums.empty() || (active_albums.count(akey) > 0);

        if (matches_q && matches_artist && matches_album) {
            filtered_track_indices.push_back(i);
        }
    }

    sort_filtered_tracks();

    if (selected_library_row >= static_cast<int>(filtered_track_indices.size())) {
        selected_library_row = 0;
    }
    selected_library_mask.assign(filtered_track_indices.size(), 0);
    if (!selected_library_mask.empty() && selected_library_row >= 0 &&
        selected_library_row < static_cast<int>(selected_library_mask.size())) {
        selected_library_mask[selected_library_row] = 1;
    }

    if (autodj_source_idx == 2) {
        rebuild_autodj_planner_pool();
        if (autodj_pool_status.ready && !autodj_transition_active && !autodj_telemetry.transition_active) {
            request_autodj_next_plan_async(false, !autodj_enabled);
        }
    }
}

void UiState::apply_column_sort(int col_id, bool ascending) {
    if (col_id < 0 || col_id >= COL_COUNT) {
        return;
    }
    sort_column_idx = col_id;
    sort_ascending  = ascending;
    tracks_table_layout.sort_col_id    = col_id;
    tracks_table_layout.sort_ascending = ascending;
    mark_session_dirty();

    sort_history.erase(
        std::remove_if(sort_history.begin(), sort_history.end(),
                       [col_id](const std::pair<int, bool>& entry) { return entry.first == col_id; }),
        sort_history.end()
    );
    sort_history.emplace_back(col_id, ascending);

    if (filtered_track_indices.size() > 1) {
        std::stable_sort(filtered_track_indices.begin(), filtered_track_indices.end(),
                         [this, col_id, ascending](int idx_a, int idx_b) {
                             int cmp = compare_tracks_by_col(all_tracks[idx_a], all_tracks[idx_b], col_id);
                             return ascending ? (cmp < 0) : (cmp > 0);
                         });
    }
}

void UiState::reset_track_sort() {
    sort_history.clear();
    sort_column_idx = -1;
    sort_ascending  = true;
    tracks_table_layout.sort_col_id    = -1;
    tracks_table_layout.sort_ascending = true;
    mark_session_dirty();
    rebuild_library_filters();
}

void UiState::sort_filtered_tracks() {
    if (filtered_track_indices.size() <= 1) {
        return;
    }

    if (sort_history.empty() && sort_column_idx >= 0 && sort_column_idx < COL_COUNT) {
        sort_history.emplace_back(sort_column_idx, sort_ascending);
    }

    for (const auto& [col_id, asc] : sort_history) {
        std::stable_sort(filtered_track_indices.begin(), filtered_track_indices.end(),
                         [this, col_id, asc](int idx_a, int idx_b) {
                             int cmp = compare_tracks_by_col(all_tracks[idx_a], all_tracks[idx_b], col_id);
                             return asc ? (cmp < 0) : (cmp > 0);
                         });
    }
}

bool UiState::is_column_visible(int col_id) const noexcept {
    if (col_id < 0 || col_id >= COL_COUNT) return false;
    if (col_id == COL_TITLE) return true;
    return (table_column_mask & (1ULL << col_id)) != 0;
}

void UiState::set_column_visible(int col_id, bool visible) noexcept {
    if (col_id < 0 || col_id == COL_TITLE || col_id >= COL_COUNT) return;
    if (visible) {
        table_column_mask |= (1ULL << col_id);
    } else {
        table_column_mask &= ~(1ULL << col_id);
    }
    tracks_table_layout.visibility_mask = table_column_mask;
    tracks_layout_apply_pending = true;
    mark_session_dirty();
}

} // namespace xcm
