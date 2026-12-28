#include "ui/app_window.hpp"
#include "ui/theme_loader.hpp"
#include "core/app_paths.hpp"
#include "core/version.hpp"
#include "platform/platform_fs.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <imgui.h>

namespace xcm {

void AppWindow::render_modals(const ThemePalette& pal) {
    const float s = state_.ui_scale;
    if (state_.show_manage_library_modal) {
        ImGui::OpenPopup("Manage Media Library");
        state_.show_manage_library_modal = false;
    }

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * s, 12.0f * s));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f * s, 6.0f * s));
    if (ImGui::BeginPopupModal("Manage Media Library", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Watched Music Directories (SQLite3 WAL + Multi-Threaded TagLib Scanner):");
        ImGui::Separator();

        if (state_.watched_folders.empty()) {
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                               "No watched folders configured yet.");
        } else {
            std::string folder_to_remove;
            if (ImGui::BeginTable("##WatchedFoldersTable", 3,
                                  ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_BordersOuter,
                                  ImVec2(560.0f * s, 0.0f))) {
                ImGui::TableSetupColumn("Directory Path", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Share on LAN",   ImGuiTableColumnFlags_WidthFixed, 108.0f * s);
                ImGui::TableSetupColumn("Action",         ImGuiTableColumnFlags_WidthFixed, 86.0f * s);
                ImGui::TableHeadersRow();

                for (int i = 0; i < static_cast<int>(state_.watched_folders.size()); ++i) {
                    const std::string& fpath = state_.watched_folders[i];
                    ImGui::PushID(i);
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted(fpath.c_str());

                    ImGui::TableSetColumnIndex(1);
                    bool share_lan = state_.is_watched_folder_shared_on_lan(fpath);
                    if (ImGui::Checkbox("##ShareOnLan", &share_lan)) {
                        state_.set_watched_folder_share_on_lan(fpath, share_lan);
                    }
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("Opt-in: When Local Network Sharing is turned on, only folders\n"
                                          "with 'Share on LAN' checked are shared with connected computers.");
                    }

                    ImGui::TableSetColumnIndex(2);
                    if (ImGui::SmallButton("[- Remove]")) {
                        folder_to_remove = fpath;
                    }
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            if (!folder_to_remove.empty()) {
                state_.remove_watched_folder(folder_to_remove);
            }
        }

        ImGui::Separator();
        ImGui::Text("Add Directory to Library:");
        ImGui::SetNextItemWidth(380.0f * s);
        ImGui::InputText("##NewWatchedDir", state_.new_folder_input, sizeof(state_.new_folder_input));
        ImGui::SameLine();
        if (ImGui::Button("[+ Add & Scan]")) {
            state_.add_watched_folder(state_.new_folder_input, true);
        }

        if (ImGui::Button("[Use Current File Browser Directory]")) {
            std::snprintf(state_.new_folder_input, sizeof(state_.new_folder_input),
                          "%s", state_.browser_current_dir.c_str());
        }

        ImGui::Separator();
        if (state_.scanner.is_scanning()) {
            size_t disc = std::max<size_t>(1, state_.scanner.files_discovered());
            size_t proc = state_.scanner.files_processed();
            float frac = std::clamp(static_cast<float>(proc) / static_cast<float>(disc), 0.0f, 1.0f);
            char prog_str[128];
            std::snprintf(prog_str, sizeof(prog_str), "Scanning: %zu / %zu files", proc, state_.scanner.files_discovered());
            ImGui::ProgressBar(frac, ImVec2(480.0f * s, 20.0f * s), prog_str);
        } else {
            size_t tracked_cnt = 0;
            for (const auto& t : state_.all_tracks) {
                if (t.in_library) tracked_cnt++;
            }
            ImGui::Text("Indexed Tracks in xcmusic.db: %zu tracks | %zu playlists",
                        tracked_cnt, state_.playlists.size());
        }

        if (ImGui::Button("[Rescan All Folders]", ImVec2(155.0f * s, 24.0f * s))) {
            state_.trigger_library_rescan();
        }
        ImGui::SameLine();
        if (ImGui::Button("[Prune Missing Files]", ImVec2(155.0f * s, 24.0f * s))) {
            state_.prune_library_missing_files();
        }
        ImGui::SameLine();
        if (ImGui::Button("[Clear Library DB]", ImVec2(145.0f * s, 24.0f * s))) {
            state_.clear_library_database();
        }

        ImGui::Separator();
        if (ImGui::Button("Close", ImVec2(120.0f * s, 24.0f * s))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("[LAN Sharing & Peers...]", ImVec2(190.0f * s, 24.0f * s))) {
            state_.workspace_tab = WorkspaceTab::MediaLibrary;
            state_.library_nav   = LibraryNavNode::SharedLibraries;
            state_.mark_session_dirty();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // =========================================================================
    // INCOMING LAN PAIRING 6-DIGIT PIN PROMPT (Auto-shown when a peer requests pairing)
    // =========================================================================
    {
        net::IncomingPairPrompt incoming;
        bool has_incoming = state_.lan_service.get_incoming_pair_prompt(incoming);
        std::string challenge_key = has_incoming ? (incoming.client_uuid + "|" + incoming.pin_6digits) : std::string();
        const bool on_lan_pane = (state_.workspace_tab == WorkspaceTab::MediaLibrary &&
                                  state_.library_nav == LibraryNavNode::SharedLibraries);
        if (has_incoming && !on_lan_pane && state_.lan_dismissed_challenge_uuid != challenge_key &&
            !ImGui::IsPopupOpen("Incoming LAN Pairing Request")) {
            ImGui::OpenPopup("Incoming LAN Pairing Request");
        }
        if (!has_incoming) {
            state_.lan_dismissed_challenge_uuid.clear();
        }
        if (ImGui::BeginPopupModal("Incoming LAN Pairing Request", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            if (!has_incoming) {
                ImGui::CloseCurrentPopup();
            } else {
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                                   "LAN Peer Pairing Request");
                ImGui::Separator();
                ImGui::Text("Peer '%s' (%s) wants to pair with this xcMusic library.",
                            incoming.client_name.c_str(), incoming.client_ip.c_str());
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                   "Enter this 6-digit PIN on '%s' within %d seconds:",
                                   incoming.client_name.c_str(), incoming.seconds_remaining);
                ImGui::Spacing();
                std::string pretty_pin = (incoming.pin_6digits.size() == 6)
                                             ? (incoming.pin_6digits.substr(0, 3) + " " + incoming.pin_6digits.substr(3, 3))
                                             : incoming.pin_6digits;
                ImGui::SetWindowFontScale(1.65f);
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary),
                                   "   [ %s ]   ", pretty_pin.c_str());
                ImGui::SetWindowFontScale(1.0f);
                ImGui::Spacing();
                ImGui::Separator();
                if (ImGui::Button("[Open Shared Libraries]", ImVec2(180.0f * s, 24.0f * s))) {
                    state_.lan_dismissed_challenge_uuid = challenge_key;
                    state_.workspace_tab = WorkspaceTab::MediaLibrary;
                    state_.library_nav   = LibraryNavNode::SharedLibraries;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button("[Reject / Cancel]", ImVec2(140.0f * s, 24.0f * s))) {
                    state_.lan_service.cancel_incoming_pair_prompt();
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button("[Hide Popup]", ImVec2(110.0f * s, 24.0f * s))) {
                    state_.lan_dismissed_challenge_uuid = challenge_key;
                    ImGui::CloseCurrentPopup();
                }
            }
            ImGui::EndPopup();
        }
    }

    // =========================================================================
    // KEYBOARD SHORTCUTS MODAL (Help -> Keyboard Shortcuts...)
    // =========================================================================
    if (state_.show_shortcuts_modal) {
        ImGui::OpenPopup("Keyboard Shortcuts");
        state_.show_shortcuts_modal = false;
    }
    if (ImGui::BeginPopupModal("Keyboard Shortcuts", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                           "xcMusic %s — Keyboard & Mouse Shortcuts Reference", XCMUSIC_VERSION_STRING);
        ImGui::Separator();

        static const struct { const char* shortcut; const char* action; } kShortcuts[] = {
            {"Space",                "Play / Pause Toggle (smooth micro fade-in/out)"},
            {"S",                    "Stop Playback (smooth micro fade-out & reset)"},
            {"P / Ctrl + Left",      "Previous Track (steps backward through Shuffle History when Shuffle is active)"},
            {"N / Ctrl + Right",     "Next Track"},
            {"Left / Right",         "Seek Backward / Forward (-5s / +5s)"},
            {"Ctrl + Up / Down",     "Master Volume Up / Down (+5% / -5%)"},
            {"M",                    "Toggle Shuffle Mode"},
            {"R",                    "Cycle Repeat Mode (Off -> Repeat All -> Repeat One)"},
            {"E / Ctrl + O",         "Open Audio File Browser (Eject)"},
            {"Ctrl + L",             "Open Manage Library Folders Dialog"},
            {"F1",                   "Switch Workspace to Media Library"},
            {"F2",                   "Switch Workspace to AutoDJ Mixing Deck"},
            {"F3",                   "Switch Workspace to Visualizations"},
            {"F4",                   "Switch Workspace to Browser / File Info"},
            {"F5",                   "Trigger Background Library Rescan"},
            {"Shift + F1",           "Open Local HTML User Manual in Default Browser"},
            {"Tab",                  "Collapse / Expand Right Docked Playlist Queue"},
            {"?",                    "Open this Keyboard Shortcuts Window"},
            {"Ctrl + Q",             "Quit xcMusic (even when Close [X] to Tray is enabled)"},
            {"Ctrl + Click",         "Toggle individual Artist / Album / Track / Queue row selection"},
            {"Shift + Click",        "Select contiguous range in Artist / Album / Track / Queue lists"},
            {"Del (Queue Focused)",  "Remove selected item(s) from Active Queue"},
            {"Ctrl + A (Queue/Lib)", "Select all items in Active Queue or Local Media Track Table"},
            {"Ctrl + I (Queue)",     "Invert selection in Active Queue"},
            {"Double-Click Slider",  "Reset Equalizer Band, Preamp, or Pan/Balance slider to 0.0"},
            {"Drag Seek Bar",        "Preview target timestamp on Digital Clock (commits seek on release)"}
        };

        if (ImGui::BeginTable("##ShortcutsTable", 2,
                              ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_BordersOuter,
                              ImVec2(640.0f * s, 0.0f))) {
            ImGui::TableSetupColumn("Shortcut / Gesture", ImGuiTableColumnFlags_WidthFixed, 175.0f * s);
            ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableHeadersRow();
            for (const auto& sc : kShortcuts) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary), "%s", sc.shortcut);
                ImGui::TableSetColumnIndex(1);
                ImGui::TextUnformatted(sc.action);
            }
            ImGui::EndTable();
        }

        ImGui::Separator();
        if (ImGui::Button("Close", ImVec2(120.0f * s, 24.0f * s))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // =========================================================================
    // ABOUT XCMUSIC MODAL (Version, AGPLv3+ License & Clickable Library Links)
    // =========================================================================
    if (state_.show_about_modal) {
        ImGui::OpenPopup("About xcMusic");
        state_.show_about_modal = false;
    }
    if (ImGui::BeginPopupModal("About xcMusic", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                           "xcMusic %s  (Built %s)", XCMUSIC_VERSION_STRING, XCMUSIC_BUILD_DATE);
#ifdef _WIN32
        ImGui::Text("Native Windows 7+ / Linux High-Density Music Player + Classical DSP AutoDJ Engine");
#else
        ImGui::Text("Native Linux/Wayland High-Density Music Player + Classical DSP AutoDJ Engine");
#endif
        ImGui::Text("Live Radio Companion API:");
        ImGui::SameLine();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary),
                           "v%s (/radio/v%d)", XCMUSIC_RADIO_API_VERSION_STRING, XCMUSIC_RADIO_API_VERSION_MAJOR);
        ImGui::Separator();

        ImGui::Text("Project License:");
        ImGui::SameLine();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary),
                           "%s (%s)", XCMUSIC_LICENSE_NAME, XCMUSIC_LICENSE_SPDX);
        ImGui::TextDisabled("Copyright (C) 2026 0xDontCare");
        if (ImGui::SmallButton("[View GNU AGPLv3 License Online]")) {
            open_url_or_path_utf8("https://www.gnu.org/licenses/agpl-3.0.html");
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("[Open Local LICENSE]")) {
            namespace fs = std::filesystem;
            std::error_code ec;
            fs::path exe_dir = fs_from_utf8(executable_directory());
            const fs::path candidates[] = {
                exe_dir / "LICENSE",
                exe_dir.parent_path() / "LICENSE",
                fs::absolute(fs_from_utf8("LICENSE"), ec),
                exe_dir / "LICENSE.md",
                exe_dir.parent_path() / "LICENSE.md",
                fs::absolute(fs_from_utf8("LICENSE.md"), ec)
            };
            bool opened = false;
            for (const auto& cand : candidates) {
                std::error_code cec;
                if (!cand.empty() && fs::is_regular_file(cand, cec)) {
                    fs::path canon = fs::weakly_canonical(cand, cec);
#ifdef _WIN32
                    open_url_or_path_utf8(fs_to_utf8(cec ? cand : canon));
#else
                    open_url_or_path_utf8(path_to_file_uri(fs_to_utf8(cec ? cand : canon)));
#endif
                    opened = true;
                    break;
                }
            }
            if (!opened) {
                open_url_or_path_utf8("https://www.gnu.org/licenses/agpl-3.0.html");
            }
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("[Third-Party Notices]")) {
            namespace fs = std::filesystem;
            std::error_code ec;
            fs::path exe_dir = fs_from_utf8(executable_directory());
            const fs::path candidates[] = {
                exe_dir / "THIRD_PARTY_LICENSES.md",
                exe_dir.parent_path() / "THIRD_PARTY_LICENSES.md",
                fs::absolute(fs_from_utf8("THIRD_PARTY_LICENSES.md"), ec)
            };
            for (const auto& cand : candidates) {
                std::error_code cec;
                if (!cand.empty() && fs::is_regular_file(cand, cec)) {
                    fs::path canon = fs::weakly_canonical(cand, cec);
#ifdef _WIN32
                    open_url_or_path_utf8(fs_to_utf8(cec ? cand : canon));
#else
                    open_url_or_path_utf8(path_to_file_uri(fs_to_utf8(cec ? cand : canon)));
#endif
                    break;
                }
            }
        }

        ImGui::Separator();
        ImGui::Text("External Libraries & Open-Source Acknowledgements:");

        static const struct {
            const char* name;
            const char* role;
            const char* license;
            const char* url;
        } kLibs[] = {
#ifdef _WIN32
            {"Win32 + Direct3D",   "Native Win32 windowing, DWM Aero Glass & Direct3D 9/11", "System SDK",  "https://learn.microsoft.com/en-us/windows/win32/"},
            {"Dear ImGui",         "Immediate-mode graphical user interface (docking)",  "MIT",              "https://github.com/ocornut/imgui"},
            {"miniaudio",          "Audio I/O (WASAPI/DirectSound/WinMM) + dr_flac/mp3/wav", "MIT-0 / PD",   "https://github.com/mackron/miniaudio"},
#else
            {"SDL3",               "Native Wayland windowing & OpenGL 3.3 Core context", "Zlib",             "https://github.com/libsdl-org/SDL"},
            {"Dear ImGui",         "Immediate-mode graphical user interface (docking)",  "MIT",              "https://github.com/ocornut/imgui"},
            {"miniaudio",          "Audio I/O (PipeWire/Pulse/ALSA) + dr_flac/dr_mp3/dr_wav", "MIT-0 / PD",       "https://github.com/mackron/miniaudio"},
#endif
            {"SQLite3",            "Unified WAL media library & AutoDJ database",        "Public Domain",    "https://www.sqlite.org/"},
            {"TagLib",             "Audio metadata & embedded cover art extraction",     "LGPL-2.1 / MPL",   "https://github.com/taglib/taglib"},
            {"libvorbis",          "Ogg Vorbis codec backend (libvorbisfile)",           "BSD-3-Clause",     "https://xiph.org/vorbis/"},
            {"opusfile / libopus", "Ogg Opus 48 kHz codec backend",                      "BSD-3-Clause",     "https://opus-codec.org/"},
#ifndef _WIN32
            {"Fontconfig",         "Distro-agnostic multilingual system font discovery", "MIT",              "https://www.freedesktop.org/wiki/Software/fontconfig/"},
#endif
            {"FreeType 2",         "Dynamic multilingual Unicode font rasterization",    "FTL / GPLv2+",     "https://freetype.org/"},
            {"Rubber Band",        "Real-time time-stretching & pitch-shifting DSP",     "GPL-2.0-or-later", "https://breakfastquay.com/rubberband/"},
            {"FFTW3 (fftw3f)",     "Fast Fourier Transform for spectrum & MIR STFT",     "GPL-2.0-or-later", "https://www.fftw.org/"},
            {"Mbed TLS",           "TLS 1.3 & X.509 mutual TOFU crypto for LAN federation", "Apache-2.0",    "https://github.com/Mbed-TLS/mbedtls"},
            {"xxHash",             "64-bit deterministic track_id hashing (xxHash64)",   "BSD-2-Clause",     "https://github.com/Cyan4973/xxHash"},
#ifndef _WIN32
            {"systemd (sd-bus)",   "MPRIS2 D-Bus media player service integration",      "LGPL-2.1+",        "https://github.com/systemd/systemd"},
#endif
            {"stb_image",          "Album cover art PNG / JPEG decoding",                "MIT / PD",         "https://github.com/nothings/stb"}
        };

        if (ImGui::BeginTable("##AboutLibsTable", 4,
                              ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_BordersOuter,
                              ImVec2(std::min(720.0f * s, ImGui::GetMainViewport()->Size.x - 48.0f * s), 230.0f * s))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Library",    ImGuiTableColumnFlags_WidthFixed, 130.0f * s);
            ImGui::TableSetupColumn("Role",       ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("License",    ImGuiTableColumnFlags_WidthFixed, 115.0f * s);
            ImGui::TableSetupColumn("Repository", ImGuiTableColumnFlags_WidthFixed, 95.0f * s);
            ImGui::TableHeadersRow();

            for (int i = 0; i < static_cast<int>(sizeof(kLibs) / sizeof(kLibs[0])); ++i) {
                ImGui::PushID(i);
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_primary), "%s", kLibs[i].name);
                ImGui::TableSetColumnIndex(1);
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary), "%s", kLibs[i].role);
                ImGui::TableSetColumnIndex(2);
                ImGui::TextUnformatted(kLibs[i].license);
                ImGui::TableSetColumnIndex(3);
                if (ImGui::SmallButton("[Open Repo]")) {
                    open_url_or_path_utf8(kLibs[i].url);
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", kLibs[i].url);
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }

        ImGui::Separator();
        if (ImGui::Button("OK", ImVec2(120.0f * s, 24.0f * s))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // =========================================================================
    // UNPLAYABLE / CORRUPTED AUDIO FILE ERROR MODAL
    // =========================================================================
    if (state_.show_playback_error_modal) {
        ImGui::OpenPopup("Unplayable Audio File");
        state_.show_playback_error_modal = false;
    }
    if (ImGui::BeginPopupModal("Unplayable Audio File", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.vis_peak),
                           "Decoder Error — File Cannot Be Played");
        ImGui::Separator();
        ImGui::PushTextWrapPos(480.0f * s);
        ImGui::TextUnformatted(state_.playback_error_msg.empty()
                                   ? "The selected file has an invalid magic signature or unsupported audio stream."
                                   : state_.playback_error_msg.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Separator();
        if (ImGui::Button("Dismiss", ImVec2(120.0f * s, 24.0f * s))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    render_change_path_modal(pal);
    render_search_help_modal(pal);
    render_theme_help_modal(pal);
    render_metadata_editor_modal(pal);
    if (!state_.album_art_viewer.from_editor) {
        render_album_art_viewer_modal(pal);
    }
    ImGui::PopStyleVar(2);
}

// =============================================================================
// SEARCH QUERY REFERENCE MODAL (Help -> Search Query Reference...)
// =============================================================================
void AppWindow::render_search_help_modal(const ThemePalette& pal) {
    const float s = state_.ui_scale;
    if (state_.show_search_help_modal) {
        ImGui::OpenPopup("Search Query Reference");
        state_.show_search_help_modal = false;
    }

    ImGui::SetNextWindowSize(ImVec2(820.0f * s, 0.0f), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal("Search Query Reference", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }

    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                       "Local Media Search, Structured Clauses & Relational Numeric Queries");
    ImGui::Separator();

    ImGui::PushTextWrapPos(780.0f * s);
    ImGui::TextUnformatted(
        "Execution: Press Enter or click [Search] to apply a query (Esc reverts unsent edits; [Clear] resets "
        "immediately). Structured '?' syntax errors are reported inline with the exact column and reason.\n"
        "Free-Text Mode (no leading '?'): matches substrings (case-insensitive) across Title, Artist, "
        "Album, Genre, Album Artist, Composer, Publisher, Comment, and Filename.\n"
        "Structured Query Mode (starts with '?'): evaluates one or more attribute clauses left-to-right "
        "(logical AND) separated by '&'. Field names ignore case, spaces, hyphens, and underscores.\n"
        "Attribute-Scoped OR ('|'): chain multiple values or numeric comparisons under ONE attribute using '|' "
        "(e.g. ?artist=\"Daft Punk\"|\"Kavinsky\", ?year=2001|2005, ?year<1990|>=2020). Cross-attribute OR "
        "expressions such as ?artist=\"Daft Punk\"|year>=2001 are disallowed and match 0 tracks. Wrap values "
        "containing spaces, '&', '|', '=', '<', or '>' in quotes (\"...\" or '...') and escape literal quotes with \\\".\n"
        "Relational Numeric Operators (=, <, <=, >, >=): all numeric fields accept direct (?year<2017, ?bpm>=124) "
        "and operator-after-equals (?year=<2017, ?bpm=>=124) forms. Unset/missing metadata values (0 or absent "
        "ReplayGain) are automatically excluded from < / <= comparisons.");
    ImGui::PopTextWrapPos();

    ImGui::Spacing();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary),
                       "Examples:  ?artist=\"Daft Punk\"|\"Kavinsky\"&mir=true   |   ?year<1990|>=2020&bpm>=120   |   ?mir=false|stale");
    ImGui::Spacing();

    static const struct {
        const char* keyword;
        const char* description;
        const char* example;
    } kQueryKeywords[] = {
        {"artist",                        "Exact track artist name (case-insensitive; supports '|' OR)",                     "?artist=\"Daft Punk\"|\"Kavinsky\""},
        {"album",                         "Exact album title (case-insensitive)",                                            "?album=\"Discovery\""},
        {"title",                         "Exact track title (case-insensitive)",                                            "?title=\"Aerodynamic\""},
        {"genre",                         "Exact genre tag (case-insensitive)",                                              "?genre=\"Electronic\"|\"Synthwave\""},
        {"albumartist",                   "Exact album artist tag (also accepts album_artist / album-artist)",               "?albumartist=\"Various Artists\""},
        {"composer",                      "Exact composer credit (case-insensitive)",                                        "?composer=\"Thomas Bangalter\""},
        {"publisher / label",             "Exact record label or publisher tag",                                             "?publisher=\"Virgin Records\""},
        {"comment",                       "Exact comment field text (case-insensitive)",                                     "?comment=\"Club Edit\""},
        {"key / camelot / initialkey",    "Camelot code (1A-12B) or musical key (Am, C, F#m, Bb maj)",                       "?key=\"8A\"|\"9A\" or ?key=\"Am\""},
        {"type / codec",                  "Exact audio codec / format name (FLAC, MP3, Ogg Vorbis, Opus, WAV)",              "?type=\"FLAC\"|\"Opus\""},
        {"ext / extension",               "Exact file extension (leading dot optional)",                                     "?ext=\"flac\"|\"opus\""},
        {"filename",                      "Exact filename including extension",                                              "?filename=\"01_Track.flac\""},
        {"filepath / path",               "Exact full canonical file path on disk",                                          "?path=\"/music/track.flac\""},
        {"source / location",             "Availability source: Local, Both, or Peer(s) / LAN",                              "?source=\"Local\"|\"Both\""},
        {"mir / hasmir / mirstatus",      "AutoDJ MIR state: true/false (yes/no/1/0), v5, v4/stale, failed, local, peer",    "?mir=true or ?mir=false|stale"},
        {"year / date  [=, <, <=, >, >=]","Release year (unset year=0 excluded; supports '|' values/ranges)",                "?year<1990|>=2020 or ?year=2001|2005"},
        {"track / tracknum / tracknumber","Track number on disc (supports =, <, <=, >, >=)",                                 "?track<=3 or ?track=2"},
        {"disc / discnum / discnumber",   "Disc number (supports =, <, <=, >, >=)",                                          "?disc>=2 or ?disc=1"},
        {"rating  [=, <, <=, >, >=]",     "Star rating 0..5 (0 = unrated)",                                                  "?rating>=4 or ?rating=>3"},
        {"bpm  [=, <, <=, >, >=]",        "Effective BPM (= tolerance +/-0.5 int, +/-0.06 dec; optional 'bpm')",             "?bpm>=120&bpm<=132"},
        {"length / duration",             "Track duration in seconds, MM:SS, HH:MM:SS, or 's'/'m' units",                    "?length>3:30&length<=6m"},
        {"bitrate",                       "Stream bitrate in kbps (optional 'kbps' suffix)",                                 "?bitrate>=320kbps"},
        {"playcount / plays",             "Play history count (0 = unplayed)",                                               "?plays>=5 or ?playcount=0"},
        {"filesize / size",               "File size in bytes or KB / MB / GB (1024-based)",                                 "?size>=20MB&size<100MB"},
        {"samplerate",                    "Sample rate in Hz or kHz (e.g. 44100, 48kHz, 96kHz)",                             "?samplerate>=48kHz"},
        {"trackgain / track_gain",        "ReplayGain Track Gain in dB (optional 'dB'; absent excluded)",                    "?trackgain<=-6dB"},
        {"albumgain / album_gain",        "ReplayGain Album Gain in dB (optional 'dB'; absent excluded)",                    "?albumgain>-4.5"}
    };

    if (ImGui::BeginTable("##SearchQueryRefTable", 3,
                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                          ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_BordersOuter,
                          ImVec2(790.0f * s, 340.0f * s))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Keyword / Aliases", ImGuiTableColumnFlags_WidthFixed, 195.0f * s);
        ImGui::TableSetupColumn("Description",       ImGuiTableColumnFlags_WidthStretch, 1.55f);
        ImGui::TableSetupColumn("Example",           ImGuiTableColumnFlags_WidthFixed, 210.0f * s);
        ImGui::TableHeadersRow();

        for (const auto& kw : kQueryKeywords) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary), "%s", kw.keyword);
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(kw.description);
            ImGui::TableSetColumnIndex(2);
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary), "%s", kw.example);
        }
        ImGui::EndTable();
    }

    ImGui::Separator();
    if (ImGui::Button("Close", ImVec2(120.0f * s, 24.0f * s))) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// =============================================================================
// CHANGE QUEUE ENTRY PATH MODAL (Local Active Queue Entry Only — No DB Writes)
// =============================================================================
void AppWindow::render_change_path_modal(const ThemePalette& pal) {
    const float s = state_.ui_scale;
    auto& cp = state_.change_path_modal;

    if (cp.open_requested) {
        ImGui::OpenPopup("Change Entry Path");
        cp.open_requested = false;
    }

    ImGui::SetNextWindowSize(ImVec2(580.0f * s, 0.0f), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal("Change Entry Path", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }

    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                       "Change Local Active Queue Entry Path");
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                       "Updates only this active queue item without modifying the Media Library database.");
    ImGui::Separator();

    ImGui::Text("Current Path:");
    ImGui::PushTextWrapPos(540.0f * s);
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                       "%s", cp.current_path.empty() ? "(empty)" : cp.current_path.c_str());
    ImGui::PopTextWrapPos();

    ImGui::Spacing();
    ImGui::Text("New Path:");
    ImGui::SetNextItemWidth(455.0f * s);
    bool submit = ImGui::InputText("##ChangeEntryNewPath", cp.new_path, sizeof(cp.new_path),
                                   ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if (ImGui::Button("Browse...", ImVec2(82.0f * s, 0.0f))) {
        open_change_path_browse_dialog();
    }

    if (!cp.error_msg.empty()) {
        ImGui::Spacing();
        ImGui::PushTextWrapPos(540.0f * s);
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.vis_peak), "%s", cp.error_msg.c_str());
        ImGui::PopTextWrapPos();
    }

    ImGui::Separator();
    if (ImGui::Button("Apply", ImVec2(110.0f * s, 24.0f * s)) || submit) {
        std::string err;
        if (state_.queue_change_entry_path(cp.queue_pos, cp.new_path, &err)) {
            cp.error_msg.clear();
            ImGui::CloseCurrentPopup();
        } else {
            cp.error_msg = err.empty() ? "Failed to update entry path." : err;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(110.0f * s, 24.0f * s))) {
        cp.error_msg.clear();
        ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
}

// =============================================================================
// TABBED METADATA EDITOR MODAL (Basic Tags | Credits & DJ / ReplayGain | File Properties & Artwork)
// =============================================================================
void AppWindow::render_metadata_editor_modal(const ThemePalette& pal) {
    const float s = state_.ui_scale;
    auto& ed = state_.metadata_editor;

    if (ed.open_requested) {
        ImGui::OpenPopup("Metadata Editor / File Info");
        ed.open_requested = false;
    }

    ImGui::SetNextWindowSize(ImVec2(660.0f * s, 520.0f * s), ImGuiCond_Appearing);
    bool modal_open = true;
    if (!ImGui::BeginPopupModal("Metadata Editor / File Info", &modal_open, ImGuiWindowFlags_None)) {
        if (ed.is_open) {
            state_.metadata_editor_cancel_replaygain();
            if (state_.album_art_viewer.from_editor) {
                state_.close_album_art_viewer();
            }
        }
        ed.is_open = false;
        return;
    }
    ed.is_open = true;

    const size_t n_targets = ed.target_track_indices.size();
    const bool is_batch = (n_targets > 1);
    const UiTrack* single_trk = (!is_batch && n_targets == 1 &&
                                 ed.target_track_indices[0] >= 0 &&
                                 ed.target_track_indices[0] < static_cast<int>(state_.all_tracks.size()))
                                    ? &state_.all_tracks[ed.target_track_indices[0]]
                                    : nullptr;

    // Header summary + Tracked/Untracked status badge
    if (single_trk) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                           "%s — %s", single_trk->artist.c_str(), single_trk->title.c_str());
    } else {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                           "Batch Editing %zu Tracks", n_targets);
    }

    bool any_overrides = false;
    for (int tidx : ed.target_track_indices) {
        if (tidx >= 0 && tidx < static_cast<int>(state_.all_tracks.size()) &&
            state_.all_tracks[tidx].override_mask != 0u) {
            any_overrides = true;
            break;
        }
    }

    if (ed.is_read_only_remote) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary),
                           "[LAN Peer Track(s) — Read-Only Metadata Inspector (Tag Writing Disabled; Local Personal Rating Enabled)]");
    } else if (ed.all_targets_tracked) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary),
                           "%s", any_overrides
                                     ? "[Tracked Library File(s) — DB Overrides Active]"
                                     : "[Tracked Library File(s) — xcmusic.db]");
    } else {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.vis_peak),
                           "[Untracked / External File(s) — Save to Database & Save Both Disabled]");
    }

    ImGui::Separator();

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const float field_w = std::max(180.0f * s, avail_w - 135.0f * s);
    const float footer_reserve = 92.0f * s;
    const float body_h = std::max(180.0f * s, ImGui::GetContentRegionAvail().y - footer_reserve);
    const ImGuiInputTextFlags ro_flags = ed.is_read_only_remote ? ImGuiInputTextFlags_ReadOnly : ImGuiInputTextFlags_None;

    auto hint_for = [&](uint32_t bit, const char* normal_hint) -> const char* {
        if (is_batch && (ed.multi_value_mask & bit) && !(ed.dirty_field_mask & bit)) {
            return "<multiple values — leave blank to keep>";
        }
        return normal_hint;
    };

    auto labeled_text = [&](const char* label, const char* id, char* buf, size_t buf_sz, uint32_t bit, const char* hint = "") {
        ImGui::AlignTextToFramePadding();
        ImGui::Text("%-14s", label);
        ImGui::SameLine(125.0f * s);
        ImGui::SetNextItemWidth(field_w);
        if (ImGui::InputTextWithHint(id, hint_for(bit, hint), buf, buf_sz, ro_flags) && !ed.is_read_only_remote) {
            ed.dirty_field_mask |= bit;
            ed.multi_value_mask &= ~bit;
        }
        if (is_batch && (ed.dirty_field_mask & bit)) {
            ImGui::SameLine();
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary), "*");
        }
    };

    ImGui::BeginChild("##MetadataTabsRegion", ImVec2(0.0f, body_h), ImGuiChildFlags_None);
    if (ImGui::BeginTabBar("##MetadataEditorTabs")) {
        // ---------------------------------------------------------------------
        // Tab 1: Basic Tags
        // ---------------------------------------------------------------------
        if (ImGui::BeginTabItem("Basic Tags")) {
            ImGui::Dummy(ImVec2(1.0f, 4.0f * s));
            labeled_text("Title:",        "##EdTitle",       ed.title,        sizeof(ed.title),        OVR_TITLE);
            labeled_text("Artist:",       "##EdArtist",      ed.artist,       sizeof(ed.artist),       OVR_ARTIST);
            labeled_text("Album:",        "##EdAlbum",       ed.album,        sizeof(ed.album),        OVR_ALBUM);
            labeled_text("Album Artist:", "##EdAlbumArtist", ed.album_artist, sizeof(ed.album_artist), OVR_ALBUM_ARTIST);
            labeled_text("Genre:",        "##EdGenre",       ed.genre,        sizeof(ed.genre),        OVR_GENRE);

            // Compact numeric row: Year | Track # | Disc #
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%-14s", "Year / # / D:");
            ImGui::SameLine(125.0f * s);
            const float num_w = std::max(60.0f * s, (field_w - 135.0f * s) / 3.0f);
            ImGui::SetNextItemWidth(num_w);
            if (ImGui::InputTextWithHint("##EdYear", hint_for(OVR_YEAR, "Year"), ed.year_str, sizeof(ed.year_str),
                                         ImGuiInputTextFlags_CharsDecimal | ro_flags) && !ed.is_read_only_remote) {
                ed.dirty_field_mask |= OVR_YEAR;
                ed.multi_value_mask &= ~OVR_YEAR;
            }
            ImGui::SameLine();
            ImGui::Text("Trk:");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(num_w);
            if (ImGui::InputTextWithHint("##EdTrk", hint_for(OVR_TRACK_NUM, "#"), ed.track_num_str, sizeof(ed.track_num_str),
                                         ImGuiInputTextFlags_CharsDecimal | ro_flags) && !ed.is_read_only_remote) {
                ed.dirty_field_mask |= OVR_TRACK_NUM;
                ed.multi_value_mask &= ~OVR_TRACK_NUM;
            }
            ImGui::SameLine();
            ImGui::Text("Disc:");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(num_w);
            if (ImGui::InputTextWithHint("##EdDisc", hint_for(OVR_DISC_NUM, "1"), ed.disc_num_str, sizeof(ed.disc_num_str),
                                         ImGuiInputTextFlags_CharsDecimal | ro_flags) && !ed.is_read_only_remote) {
                ed.dirty_field_mask |= OVR_DISC_NUM;
                ed.multi_value_mask &= ~OVR_DISC_NUM;
            }

            // Rating selector (persisted locally in tracks or isolated remote_user_stats)
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%-14s", ed.is_read_only_remote ? "Local Rating:" : "Rating:");
            ImGui::SameLine(125.0f * s);
            ImGui::BeginDisabled(!ed.all_targets_tracked && !ed.is_read_only_remote);
            for (int r = 0; r <= 5; ++r) {
                ImGui::PushID(r);
                char r_btn[16];
                if (r == 0) std::snprintf(r_btn, sizeof(r_btn), "Clear");
                else        std::snprintf(r_btn, sizeof(r_btn), "%d*", r);
                const bool active = (!ed.rating_multi_value || ed.rating_dirty) && (ed.rating == r);
                if (active) {
                    ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_primary);
                    ImGui::PushStyleColor(ImGuiCol_Text,   pal.text_on_accent);
                }
                if (ImGui::SmallButton(r_btn)) {
                    ed.rating             = r;
                    ed.rating_dirty       = true;
                    ed.rating_multi_value = false;
                }
                if (active) ImGui::PopStyleColor(2);
                if (r < 5) ImGui::SameLine();
                ImGui::PopID();
            }
            ImGui::EndDisabled();

            // Multi-line Comment
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%-14s", "Comment:");
            ImGui::SameLine(125.0f * s);
            if (ImGui::InputTextMultiline("##EdComment", ed.comment, sizeof(ed.comment),
                                          ImVec2(field_w, 72.0f * s), ro_flags) && !ed.is_read_only_remote) {
                ed.dirty_field_mask |= OVR_COMMENT;
                ed.multi_value_mask &= ~OVR_COMMENT;
            }

            ImGui::EndTabItem();
        }

        // ---------------------------------------------------------------------
        // Tab 2: Credits & DJ / ReplayGain
        // ---------------------------------------------------------------------
        if (ImGui::BeginTabItem("Credits & DJ / ReplayGain")) {
            ImGui::Dummy(ImVec2(1.0f, 4.0f * s));
            labeled_text("Composer:",  "##EdComposer",  ed.composer,  sizeof(ed.composer),  OVR_COMPOSER);
            labeled_text("Publisher:", "##EdPublisher", ed.publisher, sizeof(ed.publisher), OVR_PUBLISHER, "Record Label / Organization");

            ImGui::Separator();
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary), "DJ Tempo & Harmonic Key (Authoritative BPM Precedence)");

            ImGui::AlignTextToFramePadding();
            ImGui::Text("%-14s", "BPM (Tag):");
            ImGui::SameLine(125.0f * s);
            ImGui::SetNextItemWidth(130.0f * s);
            if (ImGui::InputTextWithHint("##EdBpm", hint_for(OVR_TAG_BPM, "e.g. 124.0"), ed.bpm_str, sizeof(ed.bpm_str), ro_flags) &&
                !ed.is_read_only_remote) {
                ed.dirty_field_mask |= OVR_TAG_BPM;
                ed.multi_value_mask &= ~OVR_TAG_BPM;
                ed.copy_mir_bpm_batch_pending = false;
            }
            ImGui::SameLine();
            if (single_trk) {
                if (single_trk->mir_status == 1 && single_trk->mir_bpm > 0.0f) {
                    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                       "MIR: %.1f BPM", single_trk->mir_bpm);
                } else {
                    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                       "MIR: pending");
                }
            }

            // Explicit Copy MIR nominal_bpm to BPM Tag action
            auto is_blank_str = [](const char* p) {
                if (!p) return true;
                while (*p) {
                    if (!std::isspace(static_cast<unsigned char>(*p))) return false;
                    ++p;
                }
                return true;
            };
            const bool can_copy_mir = !ed.is_read_only_remote &&
                                      (single_trk
                                           ? (single_trk->mir_status == 1 && single_trk->mir_bpm > 0.0f && is_blank_str(ed.bpm_str))
                                           : ed.any_missing_bpm_with_mir);
            ImGui::SetCursorPosX(125.0f * s);
            ImGui::BeginDisabled(!can_copy_mir);
            if (ImGui::Button("[Copy MIR nominal_bpm to BPM Tag]")) {
                state_.metadata_editor_copy_mir_bpm();
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("Copies AutoDJ MIR-estimated nominal_bpm into the BPM Tag field\n"
                                  "(available on local library tracks when BPM Tag is empty and MIR analysis has completed).");
            }

            ImGui::AlignTextToFramePadding();
            ImGui::Text("%-14s", "Key (Camelot):");
            ImGui::SameLine(125.0f * s);
            ImGui::SetNextItemWidth(130.0f * s);
            if (ImGui::InputTextWithHint("##EdKey", hint_for(OVR_CAMELOT_KEY, "e.g. 8A or Am"), ed.key_str, sizeof(ed.key_str), ro_flags) &&
                !ed.is_read_only_remote) {
                ed.dirty_field_mask |= OVR_CAMELOT_KEY;
                ed.multi_value_mask &= ~OVR_CAMELOT_KEY;
            }
            ImGui::SameLine();
            ImGui::BeginDisabled(ed.is_read_only_remote);
            ImGui::SetNextItemWidth(115.0f * s);
            if (ImGui::BeginCombo("##EdKeyCombo", "Pick Key...")) {
                if (ImGui::Selectable("(Clear Key)", false)) {
                    ed.key_str[0] = '\0';
                    ed.dirty_field_mask |= OVR_CAMELOT_KEY;
                    ed.multi_value_mask &= ~OVR_CAMELOT_KEY;
                }
                for (int k = 0; k < 24; ++k) {
                    const char* kname = UiState::camelot_key_name(static_cast<uint8_t>(k));
                    if (ImGui::Selectable(kname, std::strcmp(ed.key_str, kname) == 0)) {
                        std::snprintf(ed.key_str, sizeof(ed.key_str), "%s", kname);
                        ed.dirty_field_mask |= OVR_CAMELOT_KEY;
                        ed.multi_value_mask &= ~OVR_CAMELOT_KEY;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::EndDisabled();

            ImGui::Separator();
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary),
                               "ReplayGain 2.0 Loudness Normalization (EBU R128 / BS.1770-4, -18.0 LUFS)");

            // Track Gain input (supports calculated per-track batch gains cleanly)
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%-14s", "Track Gain:");
            ImGui::SameLine(125.0f * s);
            ImGui::SetNextItemWidth(field_w);
            const char* trk_gain_hint = ed.batch_track_gains_pending
                                            ? "<calculated per-track gains ready — click Save>"
                                            : hint_for(OVR_TRACK_GAIN, "e.g. -6.42 (blank to clear)");
            if (ImGui::InputTextWithHint("##EdTrkGain", trk_gain_hint, ed.track_gain_str, sizeof(ed.track_gain_str), ro_flags) &&
                !ed.is_read_only_remote) {
                ed.dirty_field_mask |= OVR_TRACK_GAIN;
                ed.multi_value_mask &= ~OVR_TRACK_GAIN;
                ed.batch_track_gains_pending = false;
                ed.calculated_track_gains.clear();
                ed.calculated_track_peaks.clear();
            }
            if ((is_batch && (ed.dirty_field_mask & OVR_TRACK_GAIN)) || ed.batch_track_gains_pending) {
                ImGui::SameLine();
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary), "*");
            }

            // Album Gain input (supports calculated per-album batch gains cleanly)
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%-14s", "Album Gain:");
            ImGui::SameLine(125.0f * s);
            ImGui::SetNextItemWidth(field_w);
            const char* alb_gain_hint = ed.batch_album_gains_pending
                                            ? "<calculated per-album gains ready — click Save>"
                                            : hint_for(OVR_ALBUM_GAIN, "e.g. -5.80 (blank to clear)");
            if (ImGui::InputTextWithHint("##EdAlbGain", alb_gain_hint,
                                         ed.album_gain_str, sizeof(ed.album_gain_str), ro_flags) &&
                !ed.is_read_only_remote) {
                ed.dirty_field_mask |= OVR_ALBUM_GAIN;
                ed.multi_value_mask &= ~OVR_ALBUM_GAIN;
                ed.batch_album_gains_pending = false;
                ed.calculated_album_gains.clear();
                ed.calculated_album_peaks.clear();
                ed.has_calculated_album_peak = false;
                ed.calculated_album_peak     = 0.0f;
            }
            if ((is_batch && (ed.dirty_field_mask & OVR_ALBUM_GAIN)) || ed.batch_album_gains_pending) {
                ImGui::SameLine();
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary), "*");
            }

            // Standalone EBU R128 / ITU-R BS.1770-4 ReplayGain 2.0 Scanner Actions + Live Progress
            const bool rg_busy = state_.replaygain_scanner.is_scanning();
            ImGui::SetCursorPosX(125.0f * s);
            ImGui::BeginDisabled(ed.is_read_only_remote || rg_busy || ed.target_track_indices.empty());
            if (ImGui::Button("[Calculate Track Gain]")) {
                state_.metadata_editor_calculate_replaygain(ReplayGainScanMode::TrackOnly);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("Measures ITU-R BS.1770-4 / EBU R128 integrated loudness (-18.0 LUFS ref)\n"
                                  "and 4x oversampled true peak per track (independent from AutoDJ MIR).");
            }
            ImGui::SameLine();
            if (ImGui::Button("[Calculate Album Gain]")) {
                state_.metadata_editor_calculate_replaygain(ReplayGainScanMode::AlbumOnly);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("Groups tracks strictly by their own album (including unselected library\n"
                                  "tracks from each selected album) and pools EBU R128 blocks per album\n"
                                  "independently. Distinct albums receive separate per-album gains.");
            }
            ImGui::EndDisabled();

            if (rg_busy) {
                const size_t done_rg = state_.replaygain_scanner.tracks_completed();
                const size_t tot_rg  = std::max<size_t>(1, state_.replaygain_scanner.tracks_total());
                const float  frac_rg = std::clamp(static_cast<float>(done_rg) / static_cast<float>(tot_rg), 0.0f, 1.0f);
                char rg_prog[128];
                std::snprintf(rg_prog, sizeof(rg_prog), "Scanning EBU R128: %zu / %zu",
                              done_rg, state_.replaygain_scanner.tracks_total());
                ImGui::SetCursorPosX(125.0f * s);
                ImGui::ProgressBar(frac_rg, ImVec2(std::max(120.0f * s, field_w - 78.0f * s), 19.0f * s), rg_prog);
                ImGui::SameLine();
                if (ImGui::SmallButton("Cancel##CancelRG")) {
                    state_.metadata_editor_cancel_replaygain();
                }
            } else if (!ed.rg_summary_msg.empty()) {
                ImGui::SetCursorPosX(125.0f * s);
                ImGui::PushTextWrapPos(125.0f * s + field_w);
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                   "%s", ed.rg_summary_msg.c_str());
                ImGui::PopTextWrapPos();
            }

            if (any_overrides && ed.all_targets_tracked) {
                ImGui::Separator();
                if (ImGui::Button("[Clear DB Overrides (Revert to File Tags)]")) {
                    state_.metadata_editor_clear_db_overrides();
                }
            }

            ImGui::EndTabItem();
        }

        // ---------------------------------------------------------------------
        // Tab 3: File Properties & Artwork
        // ---------------------------------------------------------------------
        if (ImGui::BeginTabItem("File Properties & Artwork")) {
            ImGui::Dummy(ImVec2(1.0f, 4.0f * s));
            if (single_trk) {
                const float art_sz = 148.0f * s;
                if (ImGui::BeginTable("##EdFilePropsSplit", 2, ImGuiTableFlags_None)) {
                    ImGui::TableSetupColumn("Art",   ImGuiTableColumnFlags_WidthFixed, art_sz + 14.0f * s);
                    ImGui::TableSetupColumn("Props", ImGuiTableColumnFlags_WidthStretch);
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);

                    ImVec2 art_min = ImGui::GetCursorScreenPos();
                    ImVec2 art_max(art_min.x + art_sz, art_min.y + art_sz);
                    ImDrawList* edl = ImGui::GetWindowDrawList();
                    draw_album_art_box(edl, art_min, art_max, single_trk, pal, state_.anim_time_sec,
                                       false, editor_art_tex_, ed.art_width, ed.art_height);
                    if (ed.art_width > 0 && ed.art_height > 0) {
                        if (ImGui::InvisibleButton("##EdAlbumArtBtn", ImVec2(art_sz, art_sz))) {
                            state_.open_album_art_viewer(*single_trk, true);
                        }
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                            edl->AddRect(art_min, art_max, pal.accent_primary, 0.0f, 0, 2.0f);
                            const int ow = (ed.art_orig_width > 0) ? ed.art_orig_width : ed.art_width;
                            const int oh = (ed.art_orig_height > 0) ? ed.art_orig_height : ed.art_height;
                            const char* sl = ed.art_source_label.empty() ? "Artwork" : ed.art_source_label.c_str();
                            ImGui::SetTooltip("Click to view full-size album artwork\nOriginal: %d x %d px  (%s)", ow, oh, sl);
                        }
                        const int ow = (ed.art_orig_width > 0) ? ed.art_orig_width : ed.art_width;
                        const int oh = (ed.art_orig_height > 0) ? ed.art_orig_height : ed.art_height;
                        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                           "Artwork: %dx%d px", ow, oh);
                        if (!ed.art_source_label.empty()) {
                            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                               "%s", ed.art_source_label.c_str());
                        }
                    } else {
                        ImGui::Dummy(ImVec2(art_sz, art_sz));
                        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                           "No Artwork Found");
                    }

                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextWrapped("Path: %s", single_trk->filepath.c_str());
                    ImGui::Text("Filename:     %s (%s)", single_trk->filename.c_str(), single_trk->extension.c_str());
                    ImGui::Text("Codec Type:   %s", single_trk->codec_type.empty() ? "Unknown" : single_trk->codec_type.c_str());
                    ImGui::Text("Stream:       %d kbps | %d Hz | %d ch | %s",
                                single_trk->bitrate_kbps, single_trk->sample_rate_hz, single_trk->channels,
                                UiState::format_time(single_trk->duration_sec).c_str());
                    ImGui::Text("File Size:    %s (%llu bytes)",
                                UiState::format_file_size(single_trk->file_size_bytes).c_str(),
                                static_cast<unsigned long long>(single_trk->file_size_bytes));
                    ImGui::Text("Track ID:     0x%016llx (%s)",
                                static_cast<unsigned long long>(single_trk->track_id),
                                single_trk->in_library ? "Tracked" : "Untracked");
                    ImGui::Text("File Time:    %s", UiState::format_timestamp(single_trk->mtime).c_str());
                    ImGui::Text("Date Added:   %s", UiState::format_timestamp(single_trk->date_added).c_str());
                    ImGui::Text("Last Updated: %s", UiState::format_timestamp(single_trk->last_updated_at).c_str());
                    ImGui::Text("Played:       %d time(s) (Last: %s)",
                                single_trk->play_count,
                                UiState::format_timestamp(single_trk->last_played_at).c_str());
                    std::string mir_state_str =
                        (single_trk->mir_status == 1) ? "DONE"
                                                      : (single_trk->mir_status == 2 ? "FAILED" : "PENDING");
                    if (single_trk->mir_status == 1 && single_trk->mir_version > 0) {
                        mir_state_str += " (v" + std::to_string(single_trk->mir_version);
                        if (single_trk->mir_fallback_synthetic_id != 0) {
                            mir_state_str += ", Peer Fallback";
                            if (!single_trk->mir_fallback_peer_name.empty()) {
                                mir_state_str += ": " + single_trk->mir_fallback_peer_name;
                            }
                        } else if (single_trk->mir_origin == TrackMirOrigin::Peer) {
                            mir_state_str += ", Peer";
                        }
                        mir_state_str += ")";
                    }
                    ImGui::Text("AutoDJ MIR:   %s | MIR BPM: %.1f | Key: %s | Beats: %u",
                                mir_state_str.c_str(),
                                single_trk->mir_bpm,
                                UiState::camelot_key_name(single_trk->camelot_key),
                                single_trk->num_beats);
                    ImGui::EndTable();
                }
            } else {
                uint64_t total_sz = 0;
                double total_dur = 0.0;
                size_t tracked_cnt = 0;
                for (int tidx : ed.target_track_indices) {
                    if (tidx >= 0 && tidx < static_cast<int>(state_.all_tracks.size())) {
                        const UiTrack& t = state_.all_tracks[tidx];
                        total_sz += t.file_size_bytes;
                        total_dur += t.duration_sec;
                        if (t.in_library) tracked_cnt++;
                    }
                }
                ImGui::Text("Selected Tracks: %zu (%zu tracked in DB, %zu external)",
                            n_targets, tracked_cnt, n_targets - tracked_cnt);
                ImGui::Text("Combined Size:   %s | Combined Length: %s",
                            UiState::format_file_size(total_sz).c_str(),
                            UiState::format_time(total_dur).c_str());
                ImGui::Separator();
                ImGui::BeginChild("##BatchFileList", ImVec2(0.0f, 160.0f * s), ImGuiChildFlags_Borders);
                for (int tidx : ed.target_track_indices) {
                    if (tidx >= 0 && tidx < static_cast<int>(state_.all_tracks.size())) {
                        const UiTrack& t = state_.all_tracks[tidx];
                        ImGui::BulletText("%s — %s  [%s]", t.artist.c_str(), t.title.c_str(), t.filepath.c_str());
                    }
                }
                ImGui::EndChild();
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::EndChild();

    // Feedback / Error Area
    ImGui::Separator();
    if (!ed.error_msg.empty()) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.vis_peak), "Error: %s", ed.error_msg.c_str());
    } else if (!ed.status_msg.empty()) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary), "%s", ed.status_msg.c_str());
    } else if (ed.is_read_only_remote) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                           "Read-Only Inspector: remote tags stay on the owning peer. Personal star rating is stored locally.");
    } else {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                           "Choose where to save changes: Database override, Audio File tags, or Both.");
    }

    // Bottom Save Mode Bar: [Save to Database / Save Local Rating] [Write to File] [Save Both] [Close]
    const bool rg_scanning = state_.replaygain_scanner.is_scanning();
    const bool can_save_db = ed.is_read_only_remote ? ed.rating_dirty : (ed.all_targets_tracked && !rg_scanning);
    ImGui::BeginDisabled(!can_save_db);
    if (ImGui::Button(ed.is_read_only_remote ? "[Save Local Rating]" : "[Save to Database]",
                      ImVec2(155.0f * s, 26.0f * s))) {
        state_.metadata_editor_apply_save(MetadataSaveMode::DatabaseOnly);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", ed.is_read_only_remote
                                    ? "Saves your personal star rating locally on this machine without modifying the remote peer."
                                    : (rg_scanning
                                           ? "Wait for ReplayGain scan to finish (or cancel it) before saving."
                                           : (ed.all_targets_tracked
                                                  ? "Save edits to xcmusic.db override layer without touching files on disk\n(preserved across library rescans)."
                                                  : "Disabled: only tracked library files can save metadata to the database.")));
    }

    ImGui::SameLine();
    ImGui::BeginDisabled(ed.is_read_only_remote || rg_scanning);
    if (ImGui::Button("[Write to File]", ImVec2(130.0f * s, 26.0f * s))) {
        state_.metadata_editor_apply_save(MetadataSaveMode::FileOnly);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", ed.is_read_only_remote
                                    ? "Disabled: tag editing is limited to local library files only."
                                    : (rg_scanning
                                           ? "Wait for ReplayGain scan to finish (or cancel it) before writing to files."
                                           : "Write tags permanently to audio file(s) via TagLib::FileRef::save()\nand refresh mtime, file size, playback stream, UI, and MPRIS2."));
    }

    ImGui::SameLine();
    ImGui::BeginDisabled(ed.is_read_only_remote || !ed.all_targets_tracked || rg_scanning);
    if (ImGui::Button("[Save Both]", ImVec2(120.0f * s, 26.0f * s))) {
        state_.metadata_editor_apply_save(MetadataSaveMode::Both);
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", ed.is_read_only_remote
                                    ? "Disabled: tag editing is limited to local library files only."
                                    : (rg_scanning
                                           ? "Wait for ReplayGain scan to finish (or cancel it) before saving."
                                           : (ed.all_targets_tracked
                                                  ? "Write tags permanently to audio file(s) AND synchronize xcmusic.db."
                                                  : "Disabled: only tracked library files support Save Both.")));
    }

    ImGui::SameLine();
    if (ImGui::Button("Close", ImVec2(95.0f * s, 26.0f * s))) {
        state_.metadata_editor_cancel_replaygain();
        if (state_.album_art_viewer.from_editor) {
            state_.close_album_art_viewer();
        }
        ed.is_open = false;
        ImGui::CloseCurrentPopup();
    }

    // Render nested Album Art Viewer on top of Metadata Editor without closing unsaved edits
    if (state_.album_art_viewer.from_editor) {
        render_album_art_viewer_modal(pal);
    }

    ImGui::EndPopup();
}

// =============================================================================
// CUSTOM THEME AUTHORING GUIDE MODAL (Help -> Custom Theme Guide...)
// =============================================================================
void AppWindow::render_theme_help_modal(const ThemePalette& pal) {
    const float s = state_.ui_scale;
    if (state_.show_theme_help_modal) {
        ImGui::OpenPopup("Custom Theme Authoring Guide");
        state_.show_theme_help_modal = false;
    }

    ImGui::SetNextWindowSize(ImVec2(790.0f * s, 0.0f), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal("Custom Theme Authoring Guide", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }

    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                       "xcMusic External INI Theme Engine (.theme)");
    ImGui::Separator();

    const std::string user_dir = ThemeRegistry::user_themes_dir();
    const std::string bundled_dir = ThemeRegistry::bundled_themes_dir();

    ImGui::PushTextWrapPos(755.0f * s);
    ImGui::TextUnformatted(
        "xcMusic loads themes from plain-text INI files (*.theme) at startup and whenever you click "
        "View -> Themes -> Reload Themes. Place custom .theme files in your user themes folder below "
        "to add new themes or override any built-in theme by reusing its [meta] id.");
    ImGui::PopTextWrapPos();

    ImGui::Spacing();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary), "User Themes Folder:");
    ImGui::SameLine();
    ImGui::TextUnformatted(user_dir.c_str());

    if (!bundled_dir.empty()) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary), "Bundled Themes Folder:");
        ImGui::SameLine();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary), "%s", bundled_dir.c_str());
    }

    ImGui::Spacing();
    if (ImGui::Button("[Open User Themes Folder]", ImVec2(195.0f * s, 23.0f * s))) {
        open_user_themes_folder();
    }
    ImGui::SameLine();
    if (ImGui::Button("[Reload Themes Now]", ImVec2(165.0f * s, 23.0f * s))) {
        ThemeRegistry::instance().reload();
        state_.library_status_msg = "Themes reloaded (" +
                                    std::to_string(ThemeRegistry::instance().themes().size()) + " loaded)";
    }

    ImGui::Spacing();
    static const struct {
        const char* section;
        const char* keys;
        const char* notes;
    } kThemeRef[] = {
        {"[meta]",
         "id, name, author, description, light_content, spectrogram_ramp",
         "spectrogram_ramp: studio | retro | amber | custom"},
        {"[palette]",
         "bg_main, bg_panel, bg_content, bg_content_alt, bg_recessed, bg_vis_canvas, bg_header, bg_active_tab, bg_selection, bg_popup, border_strong, border_subtle, border_dashed, text_primary, text_secondary, text_chrome, text_chrome_secondary, text_on_accent, accent_primary, accent_secondary, vis_bar_low, vis_bar_high, vis_peak, spec_stop_0..4",
         "Colors accept #RRGGBB or #RRGGBBAA hex (e.g. #F7FBFFFA). Separate chrome (bg_main/bg_panel/text_chrome) from Explorer panes (bg_content/text_primary)."},
        {"[metrics]",
         "window_rounding, child_rounding, frame_rounding, popup_rounding, scrollbar_rounding, grab_rounding, tab_rounding, window_border_size, child_border_size, frame_border_size, frame_pad_x/y, cell_pad_x/y, item_spacing_x/y",
         "Floating-point base px values automatically multiplied by UI Scale."},
        {"[glass]",
         "translucent_window, compositor_blur, kawase_blur, allow_tint_presets, tint_color, glass_opacity, ambient_cover_refraction",
         "Enables transparent Wayland framebuffer, compositor blur (KWin/Hyprland/ext-background-effect), in-app Kawase frosted sheen & tint."},
        {"[chrome]",
         "double_bevel, glossy_headers, diagonal_streaks, text_halo, bevel_inner_color, bevel_outer_color, halo_color",
         "Enables double-bevel rims, top-half glossy bar reflections, diagonal light streaks, and glowing titlebar text halos."}
    };

    if (ImGui::BeginTable("##ThemeRefTable", 3,
                          ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                          ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_BordersOuter,
                          ImVec2(760.0f * s, 185.0f * s))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Section", ImGuiTableColumnFlags_WidthFixed,   84.0f * s);
        ImGui::TableSetupColumn("Keys",    ImGuiTableColumnFlags_WidthStretch, 1.35f);
        ImGui::TableSetupColumn("Details", ImGuiTableColumnFlags_WidthStretch, 1.25f);
        ImGui::TableHeadersRow();

        for (const auto& r : kThemeRef) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary), "%s", r.section);
            ImGui::TableSetColumnIndex(1);
            ImGui::TextWrapped("%s", r.keys);
            ImGui::TableSetColumnIndex(2);
            ImGui::TextWrapped("%s", r.notes);
        }
        ImGui::EndTable();
    }

    ImGui::Spacing();
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_secondary),
                       "Copyable Starter Template (save as ~/.config/xcMusic/themes/my_custom.theme):");

    static const char kTemplateText[] =
        "; Save this file to ~/.config/xcMusic/themes/midnight_glass.theme\n"
        "[meta]\n"
        "id = midnight_glass\n"
        "name = Midnight Glass (Custom)\n"
        "author = You\n"
        "description = Translucent midnight-violet glass chrome with crisp slate content panes.\n"
        "light_content = false\n"
        "spectrogram_ramp = custom\n"
        "\n"
        "[palette]\n"
        "bg_main = #12102438\n"
        "bg_panel = #1A163240\n"
        "bg_content = #161822F4\n"
        "bg_content_alt = #1C1F2DF4\n"
        "bg_recessed = #10121AF8\n"
        "bg_vis_canvas = #0B0D14FF\n"
        "bg_header = #2A244C96\n"
        "bg_active_tab = #4E3E90D8\n"
        "bg_selection = #364072FF\n"
        "bg_popup = #181B28FA\n"
        "border_strong = #7866C8D0\n"
        "border_subtle = #3B385C99\n"
        "border_dashed = #58508AA8\n"
        "text_primary = #EAEFFFFF\n"
        "text_secondary = #9AA6C4FF\n"
        "text_chrome = #F6F8FFFF\n"
        "text_chrome_secondary = #C8D4F4E8\n"
        "text_on_accent = #0B101AFF\n"
        "accent_primary = #78A8FFFF\n"
        "accent_secondary = #58E4B8FF\n"
        "vis_bar_low = #4C88FFFF\n"
        "vis_bar_high = #C088FFFF\n"
        "vis_peak = #FF68A8FF\n"
        "spec_stop_0 = #090A14FF\n"
        "spec_stop_1 = #242068FF\n"
        "spec_stop_2 = #7838C4FF\n"
        "spec_stop_3 = #E85898FF\n"
        "spec_stop_4 = #FFF0C8FF\n"
        "\n"
        "[metrics]\n"
        "window_rounding = 4.0\n"
        "frame_rounding = 4.0\n"
        "popup_rounding = 5.0\n"
        "\n"
        "[glass]\n"
        "translucent_window = true\n"
        "compositor_blur = true\n"
        "kawase_blur = true\n"
        "allow_tint_presets = false\n"
        "tint_color = #4E3B9E\n"
        "glass_opacity = 0.68\n"
        "ambient_cover_refraction = true\n"
        "\n"
        "[chrome]\n"
        "double_bevel = true\n"
        "glossy_headers = true\n"
        "diagonal_streaks = true\n"
        "text_halo = true\n"
        "bevel_inner_color = #FFFFFF78\n"
        "bevel_outer_color = #0D0B1CD8\n"
        "halo_color = #08061488\n";

    static char template_buf[sizeof(kTemplateText)];
    static bool template_init = false;
    if (!template_init) {
        std::memcpy(template_buf, kTemplateText, sizeof(kTemplateText));
        template_init = true;
    }

    ImGui::InputTextMultiline("##CustomThemeTemplate", template_buf, sizeof(template_buf),
                              ImVec2(760.0f * s, 175.0f * s), ImGuiInputTextFlags_ReadOnly);

    ImGui::Separator();
    if (ImGui::Button("[Copy Template to Clipboard]", ImVec2(210.0f * s, 24.0f * s))) {
        ImGui::SetClipboardText(kTemplateText);
        state_.library_status_msg = "Copied custom .theme template to clipboard";
    }
    ImGui::SameLine();
    if (ImGui::Button("Close", ImVec2(120.0f * s, 24.0f * s))) {
        ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
}

// =============================================================================
// CLICK-TO-ENLARGE HIGH-RESOLUTION ALBUM ART VIEWER MODAL (Phase 15)
// =============================================================================
void AppWindow::render_album_art_viewer_modal(const ThemePalette& pal) {
    const float s = state_.ui_scale;
    auto& vw = state_.album_art_viewer;

    if (vw.open_requested) {
        ImGui::OpenPopup("Album Art Viewer");
        vw.open_requested    = false;
        vw.opened_this_frame = true;
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    if (vp) {
        ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    }

    bool modal_open = true;
    ImGuiWindowFlags flags = ImGuiWindowFlags_AlwaysAutoResize |
                             ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoSavedSettings;
    if (!ImGui::BeginPopupModal("Album Art Viewer", &modal_open, flags)) {
        if (vw.is_open) {
            state_.close_album_art_viewer();
        }
        return;
    }
    vw.is_open = true;

    const float vp_w = vp ? vp->Size.x : 1360.0f;
    const float vp_h = vp ? vp->Size.y : 820.0f;
    const float max_img_w = std::max(240.0f * s, vp_w * 0.76f - 32.0f * s);
    const float max_img_h = std::max(240.0f * s, vp_h * 0.74f - 110.0f * s);

    // Determine active texture (prefer high-res viewer texture; fall back smoothly to thumbnail while decoding)
    ImTextureID display_tex = ImTextureID_Invalid;
    int tex_w = 0;
    int tex_h = 0;
    if (viewer_art_tex_ != ImTextureID_Invalid && vw.width > 0 && vw.height > 0) {
        display_tex = viewer_art_tex_;
        tex_w = vw.width;
        tex_h = vw.height;
    } else if (vw.width > 0 && vw.height > 0) {
        // Headless mode (no GPU context) still uses decoded dimensions for aspect-ratio layout
        tex_w = vw.width;
        tex_h = vw.height;
    } else if (vw.from_editor && editor_art_tex_ != ImTextureID_Invalid && state_.metadata_editor.art_width > 0) {
        display_tex = editor_art_tex_;
        tex_w = (vw.original_width > 0) ? vw.original_width : state_.metadata_editor.art_width;
        tex_h = (vw.original_height > 0) ? vw.original_height : state_.metadata_editor.art_height;
    } else if (!vw.from_editor && cover_art_tex_ != ImTextureID_Invalid && state_.cover_art_width > 0) {
        display_tex = cover_art_tex_;
        tex_w = (vw.original_width > 0) ? vw.original_width : state_.cover_art_width;
        tex_h = (vw.original_height > 0) ? vw.original_height : state_.cover_art_height;
    } else {
        tex_w = (vw.original_width > 0) ? vw.original_width : 320;
        tex_h = (vw.original_height > 0) ? vw.original_height : 320;
    }

    const float src_w = static_cast<float>(std::max(1, tex_w));
    const float src_h = static_cast<float>(std::max(1, tex_h));
    const float fit_scale = std::min(max_img_w / src_w, max_img_h / src_h);
    // Display up to native size (or allow moderate upscale up to 2x for smaller covers while staying crisp)
    const float max_upscale = (std::max(src_w, src_h) < 160.0f)
                                  ? std::min(fit_scale, (260.0f * s) / std::max(src_w, src_h))
                                  : 2.0f;
    const float scale  = std::min(fit_scale, std::max(1.0f, max_upscale));
    const float disp_w = std::max(64.0f * s, std::round(src_w * scale));
    const float disp_h = std::max(64.0f * s, std::round(src_h * scale));

    const float content_w = std::max(disp_w, 340.0f * s);
    const float img_off_x = std::floor((content_w - disp_w) * 0.5f);
    if (img_off_x > 0.0f) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + img_off_x);
    }

    ImVec2 img_min = ImGui::GetCursorScreenPos();
    ImVec2 img_max(img_min.x + disp_w, img_min.y + disp_h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(img_min, img_max, pal.bg_recessed);
    if (display_tex != ImTextureID_Invalid) {
        dl->AddImage(display_tex, img_min, img_max);
    } else {
        const char* status_txt = vw.loading ? "Decoding high-resolution artwork..." : "Artwork Preview";
        ImVec2 ts = ImGui::CalcTextSize(status_txt);
        dl->AddText(ImVec2(img_min.x + (disp_w - ts.x) * 0.5f, img_min.y + (disp_h - ts.y) * 0.5f),
                    pal.text_secondary, status_txt);
    }
    dl->AddRect(img_min, img_max, pal.border_strong, 0.0f, 0, 1.0f);
    ImGui::Dummy(ImVec2(disp_w, disp_h));

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    // Track / Album / Artist caption
    const std::string primary_caption = !vw.title.empty() ? vw.title
                                      : (!vw.album.empty() ? vw.album : "Album Artwork");
    std::string secondary_caption;
    if (!vw.artist.empty() && !vw.album.empty()) {
        secondary_caption = vw.artist + " — " + vw.album;
    } else if (!vw.artist.empty()) {
        secondary_caption = vw.artist;
    } else if (!vw.album.empty()) {
        secondary_caption = vw.album;
    }

    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + content_w);
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary), "%s", primary_caption.c_str());
    if (!secondary_caption.empty()) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_primary), "%s", secondary_caption.c_str());
    }

    const int ow = (vw.original_width > 0) ? vw.original_width : vw.width;
    const int oh = (vw.original_height > 0) ? vw.original_height : vw.height;
    const char* src_text = (vw.source == CoverArtSource::Embedded) ? "Embedded"
                         : (!vw.source_label.empty() ? vw.source_label.c_str()
                         : (vw.source == CoverArtSource::Folder ? "Folder" : "Unknown"));
    if (ow > 0 && oh > 0) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                           "Original Resolution: %d x %d px   |   Source: %s", ow, oh, src_text);
    } else if (vw.loading) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                           "Loading native artwork metadata...");
    }
    ImGui::PopTextWrapPos();

    ImGui::Spacing();
    const float btn_w = 110.0f * s;
    const float btn_x = ImGui::GetCursorPosX() + std::max(0.0f, content_w - btn_w);
    ImGui::SetCursorPosX(btn_x);

    bool should_close = !modal_open;
    if (ImGui::Button("Close", ImVec2(btn_w, 24.0f * s))) {
        should_close = true;
    }
    if (!vw.opened_this_frame) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            should_close = true;
        } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                   !ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows |
                                           ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
            should_close = true;
        }
    }
    vw.opened_this_frame = false;

    if (should_close) {
        state_.close_album_art_viewer();
        ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
}

} // namespace xcm
