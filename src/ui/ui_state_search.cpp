#include "ui/ui_state.hpp"
#include "ui/ui_state_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>

namespace xcm {

using namespace ui_detail;

void UiState::search_library_artist(const std::string& artist) {
    if (artist.empty()) return;
    std::string q = "?artist=\"" + escape_query_quoted(artist) + "\"";
    std::snprintf(search_input, sizeof(search_input), "%s", q.c_str());
    std::snprintf(search_query, sizeof(search_query), "%s", q.c_str());
    reset_library_filter_selections();
    rebuild_library_filters();
    workspace_tab = WorkspaceTab::MediaLibrary;
    library_nav   = LibraryNavNode::LocalMedia;
}

void UiState::search_library_album(const std::string& album) {
    if (album.empty()) return;
    std::string q = "?album=\"" + escape_query_quoted(album) + "\"";
    std::snprintf(search_input, sizeof(search_input), "%s", q.c_str());
    std::snprintf(search_query, sizeof(search_query), "%s", q.c_str());
    reset_library_filter_selections();
    rebuild_library_filters();
    workspace_tab = WorkspaceTab::MediaLibrary;
    library_nav   = LibraryNavNode::LocalMedia;
}

bool UiState::is_search_input_dirty() const noexcept {
    return std::strcmp(search_input, search_query) != 0;
}

void UiState::commit_search_query() {
    std::snprintf(search_query, sizeof(search_query), "%s", search_input);
    rebuild_library_filters();
}

void UiState::clear_search_query() {
    search_input[0] = '\0';
    search_query[0] = '\0';
    active_parsed_query = ParsedSearchQuery{};
    reset_library_filter_selections();
    rebuild_library_filters();
}

void UiState::revert_search_input() {
    std::snprintf(search_input, sizeof(search_input), "%s", search_query);
}

// =============================================================================
// Focused Structured & Relational Query Search Engine (Phase 7, Phase 15 & Phase 19)
// Supports exact field matching (?artist="Name"&album="Title"), attribute-scoped OR
// chaining (?artist="Daft Punk"|"Kavinsky", ?year<1990|>=2020), MIR readiness queries
// (?mir=true|false|v5|v4|stale|failed|local|peer), and relational numeric comparisons
// (=, <, <=, >, >=) in both operator-after-equals and direct operator forms.
// Cross-attribute OR expressions (?artist="Daft Punk"|year>=2001) are invalidated.
// =============================================================================
namespace {

bool parse_leading_compare_op(const std::string& s, size_t& i, bool allow_eq, SearchCompareOp& out_op) {
    const size_t n = s.size();
    if (i >= n) return false;
    if (s[i] == '<') {
        if (i + 1 < n && s[i + 1] == '=') {
            out_op = SearchCompareOp::Le;
            i += 2;
        } else {
            out_op = SearchCompareOp::Lt;
            i += 1;
        }
        return true;
    }
    if (s[i] == '>') {
        if (i + 1 < n && s[i + 1] == '=') {
            out_op = SearchCompareOp::Ge;
            i += 2;
        } else {
            out_op = SearchCompareOp::Gt;
            i += 1;
        }
        return true;
    }
    if (allow_eq && s[i] == '=') {
        ++i;
        out_op = SearchCompareOp::Eq;
        while (i < n && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
        // Support operator-after-equals (=<=, =<, =>=, =>)
        SearchCompareOp sub_op = SearchCompareOp::Eq;
        if (parse_leading_compare_op(s, i, false, sub_op)) {
            out_op = sub_op;
        }
        return true;
    }
    return false;
}

bool is_numeric_or_relational_field(const std::string& f) {
    return f == "year" || f == "date" ||
           f == "track" || f == "tracknum" || f == "tracknumber" ||
           f == "disc" || f == "discnum" || f == "discnumber" ||
           f == "rating" ||
           f == "playcount" || f == "plays" ||
           f == "bpm" ||
           f == "length" || f == "duration" ||
           f == "bitrate" ||
           f == "filesize" || f == "size" ||
           f == "samplerate" ||
           f == "trackgain" ||
           f == "albumgain";
}

bool is_known_text_field(const std::string& f) {
    return f == "artist" ||
           f == "album" ||
           f == "title" ||
           f == "genre" ||
           f == "albumartist" ||
           f == "composer" ||
           f == "publisher" || f == "label" ||
           f == "comment" ||
           f == "key" || f == "camelot" || f == "initialkey" ||
           f == "type" || f == "codec" ||
           f == "ext" || f == "extension" ||
           f == "filename" ||
           f == "filepath" || f == "path" ||
           f == "source" || f == "location" ||
           f == "mir" || f == "hasmir" || f == "mirstatus";
}

bool is_valid_mir_token(const std::string& nv) {
    return nv == "true" || nv == "yes" || nv == "1" || nv == "ready" || nv == "analyzed" || nv == "done" ||
           nv == "false" || nv == "no" || nv == "0" || nv == "none" || nv == "missing" ||
           nv == "pending" || nv == "unanalyzed" ||
           nv == "v5" || nv == "fresh" || nv == "current" ||
           nv == "v4" || nv == "stale" || nv == "compat" || nv == "legacy" || nv == "outdated" ||
           nv == "failed" || nv == "error" ||
           nv == "local" ||
           nv == "peer" || nv == "lan" || nv == "remote" || nv == "fallback";
}

bool is_valid_source_token(const std::string& nv) {
    return nv == "local" || nv == "localonly" ||
           nv == "both" || nv == "shared" ||
           nv == "peer" || nv == "peers" || nv == "peer(s)" || nv == "lan" || nv == "remote" ||
           nv == "offline";
}

bool compare_double_op(double actual, SearchCompareOp op, double target, double eq_tol) {
    switch (op) {
        case SearchCompareOp::Eq: return std::fabs(actual - target) <= eq_tol;
        case SearchCompareOp::Lt: return actual < (target - 1e-6);
        case SearchCompareOp::Le: return actual <= (target + 1e-6);
        case SearchCompareOp::Gt: return actual > (target + 1e-6);
        case SearchCompareOp::Ge: return actual >= (target - 1e-6);
    }
    return false;
}

bool compare_int_op(int64_t actual, SearchCompareOp op, int64_t target) {
    switch (op) {
        case SearchCompareOp::Eq: return actual == target;
        case SearchCompareOp::Lt: return actual < target;
        case SearchCompareOp::Le: return actual <= target;
        case SearchCompareOp::Gt: return actual > target;
        case SearchCompareOp::Ge: return actual >= target;
    }
    return false;
}

// Extracts optional leading relational operator from a quoted numeric value such as ?year="<2017"
void split_quoted_numeric_op(SearchCompareOp in_op,
                             const std::string& in_val,
                             SearchCompareOp& out_op,
                             std::string& out_val) {
    out_op  = in_op;
    out_val = trim_str(in_val);
    if (out_op != SearchCompareOp::Eq || out_val.empty()) {
        return;
    }
    if (out_val.size() >= 2 && out_val[0] == '<' && out_val[1] == '=') {
        out_op  = SearchCompareOp::Le;
        out_val = trim_str(out_val.substr(2));
    } else if (out_val.size() >= 2 && out_val[0] == '>' && out_val[1] == '=') {
        out_op  = SearchCompareOp::Ge;
        out_val = trim_str(out_val.substr(2));
    } else if (out_val[0] == '<') {
        out_op  = SearchCompareOp::Lt;
        out_val = trim_str(out_val.substr(1));
    } else if (out_val[0] == '>') {
        out_op  = SearchCompareOp::Gt;
        out_val = trim_str(out_val.substr(1));
    }
}

bool parse_strict_int(const std::string& s, int64_t& out) {
    std::string t = trim_str(s);
    if (t.empty()) return false;
    char* end_p = nullptr;
    long long v = std::strtoll(t.c_str(), &end_p, 10);
    if (end_p == t.c_str() || *end_p != '\0') return false;
    out = static_cast<int64_t>(v);
    return true;
}

bool parse_number_and_suffix(const std::string& s, double& out_num, std::string& out_suffix, bool& out_has_decimal) {
    std::string t = trim_str(s);
    if (t.empty()) return false;
    char* end_p = nullptr;
    double v = std::strtod(t.c_str(), &end_p);
    if (end_p == t.c_str() || !std::isfinite(v)) return false;
    std::string num_part(t.c_str(), static_cast<size_t>(end_p - t.c_str()));
    out_has_decimal = (num_part.find('.') != std::string::npos);
    out_num = v;
    out_suffix = lower_strip_key(std::string(end_p));
    return true;
}

bool parse_duration_seconds(const std::string& s, double& out_sec, bool& out_has_decimal) {
    std::string t = trim_str(s);
    if (t.empty()) return false;

    // Support MM:SS or HH:MM:SS (with optional fractional seconds)
    if (t.find(':') != std::string::npos) {
        std::vector<std::string> parts;
        size_t start = 0;
        while (start <= t.size()) {
            size_t colon = t.find(':', start);
            if (colon == std::string::npos) {
                parts.push_back(trim_str(t.substr(start)));
                break;
            }
            parts.push_back(trim_str(t.substr(start, colon - start)));
            start = colon + 1;
        }
        if (parts.size() != 2 && parts.size() != 3) return false;
        double total = 0.0;
        out_has_decimal = false;
        for (size_t idx = 0; idx < parts.size(); ++idx) {
            double num = 0.0;
            std::string suf;
            bool dec = false;
            if (!parse_number_and_suffix(parts[idx], num, suf, dec) || !suf.empty() || num < 0.0) {
                return false;
            }
            if (idx + 1 < parts.size() && dec) return false;
            if (idx + 1 == parts.size()) out_has_decimal = dec;
            total = total * 60.0 + num;
        }
        out_sec = total;
        return true;
    }

    double num = 0.0;
    std::string suf;
    if (!parse_number_and_suffix(t, num, suf, out_has_decimal) || num < 0.0) return false;
    if (suf.empty() || suf == "s" || suf == "sec" || suf == "secs" || suf == "seconds") {
        out_sec = num;
        return true;
    }
    if (suf == "m" || suf == "min" || suf == "mins" || suf == "minutes") {
        out_sec = num * 60.0;
        return true;
    }
    if (suf == "h" || suf == "hr" || suf == "hrs" || suf == "hours") {
        out_sec = num * 3600.0;
        return true;
    }
    return false;
}

bool parse_file_size_bytes(const std::string& s, double& out_bytes, double& out_unit_mult) {
    double num = 0.0;
    std::string suf;
    bool dec = false;
    if (!parse_number_and_suffix(s, num, suf, dec) || num < 0.0) return false;
    if (suf.empty() || suf == "b" || suf == "byte" || suf == "bytes") {
        out_unit_mult = 1.0;
    } else if (suf == "k" || suf == "kb" || suf == "kib") {
        out_unit_mult = 1024.0;
    } else if (suf == "m" || suf == "mb" || suf == "mib") {
        out_unit_mult = 1024.0 * 1024.0;
    } else if (suf == "g" || suf == "gb" || suf == "gib") {
        out_unit_mult = 1024.0 * 1024.0 * 1024.0;
    } else {
        return false;
    }
    out_bytes = num * out_unit_mult;
    return true;
}

bool parse_sample_rate_hz(const std::string& s, double& out_hz) {
    double num = 0.0;
    std::string suf;
    bool dec = false;
    if (!parse_number_and_suffix(s, num, suf, dec) || num <= 0.0) return false;
    if (suf.empty() || suf == "hz") {
        out_hz = num;
        return true;
    }
    if (suf == "khz" || suf == "k") {
        out_hz = num * 1000.0;
        return true;
    }
    return false;
}

bool parse_bitrate_kbps(const std::string& s, double& out_kbps) {
    double num = 0.0;
    std::string suf;
    bool dec = false;
    if (!parse_number_and_suffix(s, num, suf, dec) || num < 0.0) return false;
    if (suf.empty() || suf == "kbps" || suf == "k") {
        out_kbps = num;
        return true;
    }
    return false;
}

bool parse_gain_db(const std::string& s, double& out_db) {
    double num = 0.0;
    std::string suf;
    bool dec = false;
    if (!parse_number_and_suffix(s, num, suf, dec)) return false;
    if (suf.empty() || suf == "db") {
        out_db = num;
        return true;
    }
    return false;
}

} // namespace

ParsedSearchQuery UiState::parse_search_query(const std::string& raw_query) {
    ParsedSearchQuery res;
    size_t base_off = 0;
    while (base_off < raw_query.size() && std::isspace(static_cast<unsigned char>(raw_query[base_off]))) {
        ++base_off;
    }
    std::string trimmed = trim_str(raw_query);
    if (trimmed.empty()) {
        return res;
    }

    if (trimmed[0] != '?') {
        res.is_structured = false;
        res.free_text     = trimmed;
        return res;
    }

    auto set_error = [&](size_t trimmed_pos, size_t len, std::string msg) {
        if (!res.has_error) {
            res.has_error     = true;
            res.error_pos     = base_off + trimmed_pos;
            res.error_len     = std::max<size_t>(1, len);
            res.error_message = std::move(msg);
        }
    };

    auto validate_branch_value = [&](const std::string& f,
                                     SearchCompareOp op,
                                     const std::string& v,
                                     size_t val_pos,
                                     size_t val_len) -> bool {
        if (f == "mir" || f == "hasmir" || f == "mirstatus") {
            const std::string nv = lower_strip_key(v);
            if (!is_valid_mir_token(nv)) {
                set_error(val_pos, val_len,
                          "Unknown MIR value '" + v + "' (use true, false, v5, v4/stale, failed, local, or peer)");
                return false;
            }
            return true;
        }
        if (f == "source" || f == "location") {
            const std::string nv = lower_strip_key(v);
            if (!is_valid_source_token(nv)) {
                set_error(val_pos, val_len,
                          "Unknown source '" + v + "' (use Local, Both, or Peer(s)/LAN)");
                return false;
            }
            return true;
        }
        if (f == "key" || f == "camelot" || f == "initialkey") {
            if (LibraryScanner::parse_camelot_key_tag(v) < 0) {
                set_error(val_pos, val_len,
                          "Unrecognized key '" + v + "' (use Camelot 1A-12B, OpenKey, or musical key like Am, F#m)");
                return false;
            }
            return true;
        }
        if (!is_numeric_or_relational_field(f)) {
            return true;
        }

        SearchCompareOp nop;
        std::string nval;
        split_quoted_numeric_op(op, v, nop, nval);

        if (f == "year" || f == "date") {
            if (nop == SearchCompareOp::Eq && nval.empty()) return true;
            int64_t tmp = 0;
            if (!parse_strict_int(nval, tmp)) {
                set_error(val_pos, val_len, "Invalid year '" + nval + "' (expected integer, e.g. 2016)");
                return false;
            }
            return true;
        }
        if (f == "track" || f == "tracknum" || f == "tracknumber" ||
            f == "disc" || f == "discnum" || f == "discnumber" ||
            f == "rating" ||
            f == "playcount" || f == "plays") {
            int64_t tmp = 0;
            if (!parse_strict_int(nval, tmp)) {
                set_error(val_pos, val_len, "Invalid integer '" + nval + "' for '" + f + "'");
                return false;
            }
            return true;
        }
        if (f == "bpm") {
            double q_bpm = 0.0;
            std::string suf;
            bool has_dec = false;
            if (!parse_number_and_suffix(nval, q_bpm, suf, has_dec) || (!suf.empty() && suf != "bpm")) {
                set_error(val_pos, val_len, "Invalid BPM '" + nval + "' (expected number, e.g. 124 or 124.5)");
                return false;
            }
            return true;
        }
        if (f == "length" || f == "duration") {
            double q_sec = 0.0;
            bool has_dec = false;
            if (!parse_duration_seconds(nval, q_sec, has_dec)) {
                set_error(val_pos, val_len,
                          "Invalid duration '" + nval + "' (expected seconds, MM:SS, HH:MM:SS, or s/m/h)");
                return false;
            }
            return true;
        }
        if (f == "bitrate") {
            double q_kbps = 0.0;
            if (!parse_bitrate_kbps(nval, q_kbps)) {
                set_error(val_pos, val_len, "Invalid bitrate '" + nval + "' (expected kbps, e.g. 320 or 320kbps)");
                return false;
            }
            return true;
        }
        if (f == "filesize" || f == "size") {
            double q_bytes = 0.0, um = 1.0;
            if (!parse_file_size_bytes(nval, q_bytes, um)) {
                set_error(val_pos, val_len, "Invalid file size '" + nval + "' (expected bytes or KB/MB/GB, e.g. 25MB)");
                return false;
            }
            return true;
        }
        if (f == "samplerate") {
            double q_hz = 0.0;
            if (!parse_sample_rate_hz(nval, q_hz)) {
                set_error(val_pos, val_len, "Invalid sample rate '" + nval + "' (expected Hz or kHz, e.g. 48kHz)");
                return false;
            }
            return true;
        }
        if (f == "trackgain" || f == "albumgain") {
            if (nop == SearchCompareOp::Eq && nval.empty()) return true;
            double q_db = 0.0;
            if (!parse_gain_db(nval, q_db)) {
                set_error(val_pos, val_len, "Invalid ReplayGain '" + nval + "' (expected dB, e.g. -6.5dB)");
                return false;
            }
            return true;
        }
        return true;
    };

    res.is_structured = true;
    size_t i = 1; // Skip leading '?'
    const size_t n = trimmed.size();

    while (i < n) {
        while (i < n && (std::isspace(static_cast<unsigned char>(trimmed[i])) || trimmed[i] == '&' || trimmed[i] == '?')) {
            ++i;
        }
        if (i >= n) break;

        const size_t key_start = i;
        while (i < n && trimmed[i] != '=' && trimmed[i] != '<' && trimmed[i] != '>' && trimmed[i] != '&') {
            ++i;
        }
        std::string field_raw = trimmed.substr(key_start, i - key_start);
        std::string field_disp = trim_str(field_raw);
        std::string field_key = lower_strip_key(field_raw);

        if (i >= n || trimmed[i] == '&') {
            if (!field_key.empty()) {
                SearchQueryClause cl;
                cl.field   = std::move(field_key);
                cl.op      = SearchCompareOp::Eq;
                cl.value   = "";
                cl.invalid = true;
                cl.alternatives.push_back({SearchCompareOp::Eq, "", false});
                const size_t pipe_pos = field_raw.find('|');
                if (pipe_pos != std::string::npos) {
                    set_error(key_start + pipe_pos, 1,
                              "Invalid '|' in attribute name — '|' only chains values under one attribute");
                } else if (!is_known_text_field(cl.field) && !is_numeric_or_relational_field(cl.field)) {
                    set_error(key_start, std::max<size_t>(1, field_disp.size()),
                              "Unknown attribute '" + field_disp + "' (see Help -> Search Query Reference)");
                } else {
                    set_error(i, 1,
                              "Missing operator ('=', '<', '<=', '>', '>=') after attribute '" + field_disp + "'");
                }
                res.clauses.push_back(std::move(cl));
            }
            if (i < n && trimmed[i] == '&') ++i;
            continue;
        }

        // Parse initial operator (<, <=, >, >=) or '=' optionally followed by (<, <=, >, >=)
        const size_t first_op_start = i;
        SearchCompareOp first_op = SearchCompareOp::Eq;
        parse_leading_compare_op(trimmed, i, true, first_op);
        const size_t first_op_len = std::max<size_t>(1, i - first_op_start);

        SearchQueryClause cl;
        cl.field = std::move(field_key);
        const size_t key_pipe = field_raw.find('|');
        const bool known_field = is_known_text_field(cl.field) || is_numeric_or_relational_field(cl.field);
        if (key_pipe != std::string::npos) {
            cl.invalid = true;
            set_error(key_start + key_pipe, 1,
                      "Invalid '|' in attribute name — '|' only chains values under one attribute");
        } else if (cl.field.empty()) {
            cl.invalid = true;
            set_error(first_op_start, first_op_len, "Missing attribute name before operator");
        } else if (!known_field) {
            cl.invalid = true;
            set_error(key_start, std::max<size_t>(1, field_disp.size()),
                      "Unknown attribute '" + field_disp + "' (see Help -> Search Query Reference)");
        }

        bool saw_pipe = false;
        size_t last_pipe_pos = first_op_start;
        size_t branch_idx = 0;

        while (true) {
            while (i < n && std::isspace(static_cast<unsigned char>(trimmed[i]))) ++i;

            size_t branch_op_pos = first_op_start;
            size_t branch_op_len = first_op_len;
            SearchCompareOp branch_op = (branch_idx == 0) ? first_op : SearchCompareOp::Eq;
            if (branch_idx > 0) {
                // Allow per-branch operators under the same attribute (e.g. ?year<1990|>=2020 or ?year<1990|=2005)
                if (i < n && (trimmed[i] == '<' || trimmed[i] == '>' || trimmed[i] == '=')) {
                    branch_op_pos = i;
                    parse_leading_compare_op(trimmed, i, true, branch_op);
                    branch_op_len = std::max<size_t>(1, i - branch_op_pos);
                    while (i < n && std::isspace(static_cast<unsigned char>(trimmed[i]))) ++i;
                }
            }

            std::string val;
            bool quoted = false;
            const size_t val_start = i;
            size_t val_span_len = 1;

            if (i < n && (trimmed[i] == '"' || trimmed[i] == '\'')) {
                quoted = true;
                const size_t quote_start = i;
                char quote = trimmed[i++];
                bool closed_quote = false;
                while (i < n) {
                    if (trimmed[i] == '\\' && i + 1 < n) {
                        val.push_back(trimmed[i + 1]);
                        i += 2;
                        continue;
                    }
                    if (trimmed[i] == quote) {
                        closed_quote = true;
                        ++i;
                        break;
                    }
                    val.push_back(trimmed[i++]);
                }
                val_span_len = std::max<size_t>(1, i - quote_start);
                if (!closed_quote) {
                    cl.invalid = true;
                    set_error(quote_start, val_span_len,
                              std::string("Unterminated quote — missing closing ") + quote);
                }
                while (i < n && std::isspace(static_cast<unsigned char>(trimmed[i]))) ++i;
                // Any unexpected non-delimiter characters immediately after closing quote invalidate the clause
                if (i < n && trimmed[i] != '&' && trimmed[i] != '|') {
                    cl.invalid = true;
                    set_error(i, 1, "Expected '&' or '|' after closing quote");
                    while (i < n && trimmed[i] != '&') {
                        if (trimmed[i] == '"' || trimmed[i] == '\'') {
                            char q2 = trimmed[i++];
                            while (i < n && trimmed[i] != q2) {
                                if (trimmed[i] == '\\' && i + 1 < n) ++i;
                                ++i;
                            }
                            if (i < n) ++i;
                        } else {
                            ++i;
                        }
                    }
                }
            } else {
                bool cross_attr_detected = false;
                while (i < n && trimmed[i] != '&' && trimmed[i] != '|') {
                    // Detect unquoted cross-attribute expressions after '|' (e.g. ?artist="Daft Punk"|year>=2001
                    // or ?artist="Daft Punk"|album="Discovery" or ?artist="Daft Punk"|?year>=2001)
                    if (branch_idx > 0 &&
                        (trimmed[i] == '=' || trimmed[i] == '<' || trimmed[i] == '>' ||
                         (i == val_start && trimmed[i] == '?'))) {
                        cross_attr_detected = true;
                    }
                    if (cross_attr_detected && (trimmed[i] == '"' || trimmed[i] == '\'')) {
                        // Consume quoted tail cleanly so '&' inside the invalid branch doesn't split wrongly
                        char q2 = trimmed[i++];
                        while (i < n && trimmed[i] != q2) {
                            if (trimmed[i] == '\\' && i + 1 < n) ++i;
                            ++i;
                        }
                        if (i < n) ++i;
                        continue;
                    }
                    ++i;
                }
                val = trim_str(trimmed.substr(val_start, i - val_start));
                val_span_len = std::max<size_t>(1, val.size());
                if (cross_attr_detected) {
                    cl.invalid = true;
                    set_error(val_start, val_span_len,
                              "Cross-attribute '|' is not allowed ('" + val + "'); use '&' between different attributes");
                }
            }

            if (saw_pipe && !quoted && val.empty()) {
                // Reject dangling/empty unquoted OR branches such as ?artist="Daft Punk"| or ?artist=|"Kavinsky"
                cl.invalid = true;
                set_error(last_pipe_pos, 1,
                          "Empty value next to '|' — provide a value on both sides (or \"\" for empty)");
            }

            // Non-numeric fields never permit relational operators (<, <=, >, >=) on any branch
            if (!cl.invalid && known_field && !is_numeric_or_relational_field(cl.field) &&
                branch_op != SearchCompareOp::Eq) {
                cl.invalid = true;
                set_error(branch_op_pos, branch_op_len,
                          "Relational operator is only supported on numeric fields, not '" + cl.field + "'");
            }

            // Validate branch value semantics (numeric syntax/units, ?mir enum, ?source enum, ?key)
            if (!cl.invalid && known_field) {
                if (!validate_branch_value(cl.field, branch_op, val, val_start, val_span_len)) {
                    cl.invalid = true;
                }
            }

            if (branch_idx == 0) {
                cl.op    = branch_op;
                cl.value = val;
            }
            cl.alternatives.push_back({branch_op, std::move(val), quoted});
            ++branch_idx;

            if (i < n && trimmed[i] == '|') {
                last_pipe_pos = i;
                if (branch_idx == 1 && !cl.alternatives[0].quoted && cl.alternatives[0].value.empty()) {
                    cl.invalid = true;
                    set_error(last_pipe_pos, 1,
                              "Empty value before '|' — provide a value on both sides (or \"\" for empty)");
                }
                saw_pipe = true;
                ++i; // Consume '|' and parse next alternative for the SAME attribute
                continue;
            }
            if (i < n && trimmed[i] == '&') {
                ++i; // Consume '&' and finish this clause
            }
            break;
        }

        if (!cl.field.empty() || cl.invalid) {
            res.clauses.push_back(std::move(cl));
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

    if (parsed.has_error) {
        return false;
    }

    if (parsed.clauses.empty()) {
        return true;
    }

    auto match_single_branch = [&](const std::string& f, SearchCompareOp op, const std::string& v) -> bool {
        // Text / exact-match fields (only accept '=' comparison)
        if (f == "artist") {
            return (op == SearchCompareOp::Eq) && equals_case_insensitive(t.artist, v);
        }
        if (f == "album") {
            return (op == SearchCompareOp::Eq) && equals_case_insensitive(t.album, v);
        }
        if (f == "title") {
            return (op == SearchCompareOp::Eq) && equals_case_insensitive(t.title, v);
        }
        if (f == "genre") {
            return (op == SearchCompareOp::Eq) && equals_case_insensitive(t.genre, v);
        }
        if (f == "albumartist") {
            return (op == SearchCompareOp::Eq) && equals_case_insensitive(t.album_artist, v);
        }
        if (f == "composer") {
            return (op == SearchCompareOp::Eq) && equals_case_insensitive(t.composer, v);
        }
        if (f == "publisher" || f == "label") {
            return (op == SearchCompareOp::Eq) && equals_case_insensitive(t.publisher, v);
        }
        if (f == "comment") {
            return (op == SearchCompareOp::Eq) && equals_case_insensitive(t.comment, v);
        }
        if (f == "key" || f == "camelot" || f == "initialkey") {
            if (op != SearchCompareOp::Eq) return false;
            int parsed_k = LibraryScanner::parse_camelot_key_tag(v);
            if (parsed_k >= 0) {
                return (t.camelot_key == static_cast<uint8_t>(parsed_k));
            }
            return equals_case_insensitive(UiState::camelot_key_name(t.camelot_key), v);
        }
        if (f == "type" || f == "codec") {
            return (op == SearchCompareOp::Eq) && equals_case_insensitive(t.codec_type, v);
        }
        if (f == "ext" || f == "extension") {
            if (op != SearchCompareOp::Eq) return false;
            std::string norm_v = v;
            if (!norm_v.empty() && norm_v[0] != '.') norm_v.insert(norm_v.begin(), '.');
            return equals_case_insensitive(t.extension, norm_v);
        }
        if (f == "filename") {
            return (op == SearchCompareOp::Eq) && equals_case_insensitive(t.filename, v);
        }
        if (f == "filepath" || f == "path") {
            return (op == SearchCompareOp::Eq) && equals_case_insensitive(t.filepath, v);
        }
        if (f == "source" || f == "location") {
            if (op != SearchCompareOp::Eq) return false;
            std::string nv = lower_strip_key(v);
            if (nv == "local" || nv == "localonly") {
                return (t.source_kind == TrackSourceKind::LocalOnly);
            }
            if (nv == "both" || nv == "shared") {
                return (t.source_kind == TrackSourceKind::Both);
            }
            if (nv == "peer" || nv == "peers" || nv == "peer(s)" || nv == "lan" || nv == "remote") {
                return (t.source_kind == TrackSourceKind::PeersOnly);
            }
            return equals_case_insensitive(t.source_label(), v);
        }
        if (f == "mir" || f == "hasmir" || f == "mirstatus") {
            if (op != SearchCompareOp::Eq) return false;
            const std::string nv = lower_strip_key(v);
            const bool has_playable = t.in_library && t.mir_status == 1 && t.mir_version >= kMinPlayableMirVersion;
            if (nv == "true" || nv == "yes" || nv == "1" || nv == "ready" || nv == "analyzed" || nv == "done") {
                return has_playable;
            }
            if (nv == "false" || nv == "no" || nv == "0" || nv == "none" || nv == "missing" ||
                nv == "pending" || nv == "unanalyzed") {
                return !has_playable;
            }
            if (nv == "v5" || nv == "fresh" || nv == "current") {
                return has_playable && t.mir_version >= kCurrentMirVersion;
            }
            if (nv == "v4" || nv == "stale" || nv == "compat" || nv == "legacy" || nv == "outdated") {
                return has_playable && t.mir_version < kCurrentMirVersion;
            }
            if (nv == "failed" || nv == "error") {
                return t.in_library && t.mir_status == 2;
            }
            if (nv == "local") {
                if (!has_playable) return false;
                return (t.mir_origin == TrackMirOrigin::Local) ||
                       (t.mir_origin == TrackMirOrigin::None && !t.is_remote_only());
            }
            if (nv == "peer" || nv == "lan" || nv == "remote" || nv == "fallback") {
                if (!has_playable) return false;
                return (t.mir_origin == TrackMirOrigin::Peer) ||
                       (t.mir_origin == TrackMirOrigin::None && t.is_remote_only());
            }
            return false;
        }

        // Relational numeric fields (Phase 15 & Phase 19)
        if (f == "year" || f == "date") {
            SearchCompareOp nop;
            std::string nval;
            split_quoted_numeric_op(op, v, nop, nval);
            if (nop == SearchCompareOp::Eq && nval.empty()) {
                return (t.year <= 0);
            }
            int64_t q_yr = 0;
            if (parse_strict_int(nval, q_yr)) {
                if (t.year <= 0) return false; // Exclude unset year (0) from all numeric comparisons
                return compare_int_op(t.year, nop, q_yr);
            }
            return false;
        }
        if (f == "track" || f == "tracknum" || f == "tracknumber") {
            SearchCompareOp nop;
            std::string nval;
            split_quoted_numeric_op(op, v, nop, nval);
            int64_t q_trk = 0;
            if (parse_strict_int(nval, q_trk)) {
                if (t.track_num <= 0 && (nop == SearchCompareOp::Lt || nop == SearchCompareOp::Le)) {
                    return false; // Exclude unset track # from < / <=
                }
                if (t.track_num <= 0 && nop != SearchCompareOp::Eq) {
                    return false;
                }
                return compare_int_op(t.track_num, nop, q_trk);
            }
            return false;
        }
        if (f == "disc" || f == "discnum" || f == "discnumber") {
            SearchCompareOp nop;
            std::string nval;
            split_quoted_numeric_op(op, v, nop, nval);
            int64_t q_disc = 0;
            if (parse_strict_int(nval, q_disc)) {
                if (t.disc_num <= 0 && nop != SearchCompareOp::Eq) {
                    return false; // Exclude unset disc # from relational comparisons
                }
                return compare_int_op(t.disc_num, nop, q_disc);
            }
            return false;
        }
        if (f == "rating") {
            SearchCompareOp nop;
            std::string nval;
            split_quoted_numeric_op(op, v, nop, nval);
            int64_t q_rat = 0;
            if (parse_strict_int(nval, q_rat)) {
                return compare_int_op(t.rating, nop, q_rat);
            }
            return false;
        }
        if (f == "playcount" || f == "plays") {
            SearchCompareOp nop;
            std::string nval;
            split_quoted_numeric_op(op, v, nop, nval);
            int64_t q_pc = 0;
            if (parse_strict_int(nval, q_pc)) {
                return compare_int_op(t.play_count, nop, q_pc);
            }
            return false;
        }
        if (f == "bpm") {
            SearchCompareOp nop;
            std::string nval;
            split_quoted_numeric_op(op, v, nop, nval);
            double q_bpm = 0.0;
            std::string suf;
            bool has_dec = false;
            if (parse_number_and_suffix(nval, q_bpm, suf, has_dec) && (suf.empty() || suf == "bpm")) {
                if (t.bpm <= 0.0f) return false; // Exclude unset BPM (0)
                const double eq_tol = has_dec ? 0.06 : 0.50;
                return compare_double_op(static_cast<double>(t.bpm), nop, q_bpm, eq_tol);
            }
            return false;
        }
        if (f == "length" || f == "duration") {
            SearchCompareOp nop;
            std::string nval;
            split_quoted_numeric_op(op, v, nop, nval);
            double q_sec = 0.0;
            bool has_dec = false;
            if (parse_duration_seconds(nval, q_sec, has_dec)) {
                if (t.duration_sec <= 0.0 && nop != SearchCompareOp::Eq) return false;
                const double eq_tol = has_dec ? 0.06 : 0.50;
                return compare_double_op(t.duration_sec, nop, q_sec, eq_tol);
            }
            return false;
        }
        if (f == "bitrate") {
            SearchCompareOp nop;
            std::string nval;
            split_quoted_numeric_op(op, v, nop, nval);
            double q_kbps = 0.0;
            if (parse_bitrate_kbps(nval, q_kbps)) {
                if (t.bitrate_kbps <= 0) return false; // Exclude unset bitrate (0)
                return compare_double_op(static_cast<double>(t.bitrate_kbps), nop, q_kbps, 0.5);
            }
            return false;
        }
        if (f == "filesize" || f == "size") {
            SearchCompareOp nop;
            std::string nval;
            split_quoted_numeric_op(op, v, nop, nval);
            double q_bytes = 0.0;
            double unit_mult = 1.0;
            if (parse_file_size_bytes(nval, q_bytes, unit_mult)) {
                if (t.file_size_bytes == 0) return false; // Exclude unset file size (0)
                const double eq_tol = (unit_mult > 1.0) ? std::max(1.0, unit_mult * 0.005) : 0.5;
                return compare_double_op(static_cast<double>(t.file_size_bytes), nop, q_bytes, eq_tol);
            }
            return false;
        }
        if (f == "samplerate") {
            SearchCompareOp nop;
            std::string nval;
            split_quoted_numeric_op(op, v, nop, nval);
            double q_hz = 0.0;
            if (parse_sample_rate_hz(nval, q_hz)) {
                if (t.sample_rate_hz <= 0) return false; // Exclude unset sample rate (0)
                return compare_double_op(static_cast<double>(t.sample_rate_hz), nop, q_hz, 0.5);
            }
            return false;
        }
        if (f == "trackgain") {
            SearchCompareOp nop;
            std::string nval;
            split_quoted_numeric_op(op, v, nop, nval);
            if (nop == SearchCompareOp::Eq && nval.empty()) {
                return !t.has_track_gain;
            }
            double q_db = 0.0;
            if (t.has_track_gain && parse_gain_db(nval, q_db)) {
                return compare_double_op(static_cast<double>(t.track_gain_db), nop, q_db, 0.05);
            }
            return false;
        }
        if (f == "albumgain") {
            SearchCompareOp nop;
            std::string nval;
            split_quoted_numeric_op(op, v, nop, nval);
            if (nop == SearchCompareOp::Eq && nval.empty()) {
                return !t.has_album_gain;
            }
            double q_db = 0.0;
            if (t.has_album_gain && parse_gain_db(nval, q_db)) {
                return compare_double_op(static_cast<double>(t.album_gain_db), nop, q_db, 0.05);
            }
            return false;
        }
        return false;
    };

    for (const auto& cl : parsed.clauses) {
        if (cl.invalid) {
            return false;
        }
        bool ok = false;
        if (!cl.alternatives.empty()) {
            for (const auto& br : cl.alternatives) {
                if (match_single_branch(cl.field, br.op, br.value)) {
                    ok = true;
                    break;
                }
            }
        } else {
            ok = match_single_branch(cl.field, cl.op, cl.value);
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
    active_parsed_query = parse_search_query(search_query);
    const ParsedSearchQuery& parsed_q = active_parsed_query;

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
