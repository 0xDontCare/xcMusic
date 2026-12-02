#pragma once

#include "audio/audio_engine.hpp"
#include "platform/platform_fs.hpp"
#include "ui/ui_state.hpp"

#include <cstdint>
#include <string>

namespace xcm::ui_detail {

bool          contains_case_insensitive(const std::string& haystack, const std::string& needle);
int           compare_case_insensitive(const std::string& a, const std::string& b);
bool          equals_case_insensitive(const std::string& a, const std::string& b);
std::string   trim_str(const std::string& s);
std::string   lower_strip_key(const std::string& s);
std::string   make_album_group_key(const std::string& album, int year);
int           compare_optional_float(bool ha, float a, bool hb, float b);
int           compare_tracks_by_col(const UiTrack& a, const UiTrack& b, int col_id);
void          populate_derived_path_fields(UiTrack& t);
std::string   escape_query_quoted(const std::string& val);
UiTrack       make_placeholder_ephemeral_track(const std::string& filepath);
UiTrack       db_record_to_ui_track(const DbTrackRecord& r, bool in_lib = true);
UiTrack       remote_record_to_ui_track(const DbRemoteTrackRecord& r,
                                        const std::string& peer_name,
                                        bool online_in_lib,
                                        float reliability_score = 0.0f,
                                        float ewma_rtt_ms = 0.0f);
bool          is_lossless_codec_name(const std::string& codec_type);
DbTrackRecord ui_track_to_db_record(const UiTrack& t, int64_t mtime = 0);
bool          parse_optional_float_field(const char* buf, bool& out_has_value, float& out_value);

} // namespace xcm::ui_detail
