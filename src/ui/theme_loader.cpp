#include "ui/theme_loader.hpp"
#include "core/app_paths.hpp"
#include "platform/platform_fs.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WINVER
#define WINVER 0x0601
#endif
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#endif

namespace xcm {

namespace {

std::string trim_copy(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string lower_copy(const std::string& s) {
    std::string out = s;
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

std::string strip_quotes(const std::string& s) {
    if (s.size() >= 2 &&
        ((s.front() == '"' && s.back() == '"') ||
         (s.front() == '\'' && s.back() == '\''))) {
        return s.substr(1, s.size() - 2);
    }
    return s;
}

bool parse_bool_val(const std::string& raw, bool& out_val) noexcept {
    std::string v = lower_copy(trim_copy(raw));
    if (v == "1" || v == "true" || v == "yes" || v == "on") {
        out_val = true;
        return true;
    }
    if (v == "0" || v == "false" || v == "no" || v == "off") {
        out_val = false;
        return true;
    }
    return false;
}

bool parse_float_val(const std::string& raw, float min_v, float max_v, float& out_val) noexcept {
    std::string t = trim_copy(raw);
    if (t.empty()) return false;
    char* end_p = nullptr;
    float v = std::strtof(t.c_str(), &end_p);
    if (end_p == t.c_str() || !std::isfinite(v)) return false;
    out_val = std::clamp(v, min_v, max_v);
    return true;
}

int hex_nibble(char ch) noexcept {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
    if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
    return -1;
}

std::string slug_from_filename(const std::filesystem::path& p) {
    std::string stem = lower_copy(fs_to_utf8(p.stem()));
    std::string out;
    out.reserve(stem.size());
    for (char ch : stem) {
        if (std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '-') {
            out.push_back(ch);
        } else if (std::isspace(static_cast<unsigned char>(ch))) {
            out.push_back('_');
        }
    }
    return out.empty() ? "custom_theme" : out;
}

} // namespace

const char* ThemeRegistry::legacy_enum_to_key(ThemeId id) noexcept {
    switch (id) {
        case ThemeId::WinampRetro:    return "winamp_retro";
        case ThemeId::AmberCrt:       return "amber_crt";
        case ThemeId::WireframeLight: return "wireframe_light";
        case ThemeId::Windows7Aero:   return "windows7_aero";
        case ThemeId::ClassicDark:
        default:                      return "classic_dark";
    }
}

ThemeId ThemeRegistry::key_to_legacy_enum(const std::string& id) noexcept {
    const std::string k = lower_copy(id);
    if (k == "winamp_retro")    return ThemeId::WinampRetro;
    if (k == "amber_crt")       return ThemeId::AmberCrt;
    if (k == "wireframe_light") return ThemeId::WireframeLight;
    if (k == "windows7_aero")   return ThemeId::Windows7Aero;
    return ThemeId::ClassicDark;
}

std::string ThemeRegistry::user_themes_dir() {
    namespace fs = std::filesystem;
#ifdef _WIN32
    PWSTR known = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &known)) && known) {
        fs::path p = fs::path(known) / L"xcMusic" / L"themes";
        CoTaskMemFree(known);
        return fs_to_utf8(p);
    }
    if (const wchar_t* appdata = _wgetenv(L"APPDATA"); appdata && appdata[0] != L'\0') {
        return fs_to_utf8(fs::path(appdata) / L"xcMusic" / L"themes");
    }
    return fs_to_utf8(fs::path("themes"));
#else
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && xdg[0] != '\0') {
        return (fs::path(xdg) / "xcMusic" / "themes").string();
    }
    if (const char* home = std::getenv("HOME"); home && home[0] != '\0') {
        return (fs::path(home) / ".config" / "xcMusic" / "themes").string();
    }
    return "./themes";
#endif
}

bool ThemeRegistry::ensure_user_themes_dir() {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path dir = fs_from_utf8(user_themes_dir());
    if (fs::exists(dir, ec)) {
        return fs::is_directory(dir, ec);
    }
    return fs::create_directories(dir, ec);
}

std::string ThemeRegistry::bundled_themes_dir() {
    namespace fs = std::filesystem;
    std::error_code ec;

    // 1. Prioritize executable-relative themes/ first (portable/installed bundle layout,
    //    then dev build tree build/xcMusic -> ../themes) so CWD never shadows bundled themes.
    const std::string exe_dir_str = executable_directory();
    if (!exe_dir_str.empty()) {
        const fs::path exe_dir = fs_from_utf8(exe_dir_str);
        if (fs::is_directory(exe_dir / "themes", ec)) {
            return fs_to_utf8(exe_dir / "themes");
        }
        if (exe_dir.has_parent_path() && fs::is_directory(exe_dir.parent_path() / "themes", ec)) {
            return fs_to_utf8(exe_dir.parent_path() / "themes");
        }
    }

    // 2. Fallback to current working directory themes/
    if (fs::is_directory(fs_from_utf8("themes"), ec)) {
        return fs_to_utf8(fs::weakly_canonical(fs_from_utf8("themes"), ec));
    }
    return "themes";
}

bool ThemeRegistry::parse_hex_color(const std::string& hex_str, ImU32& out_col) noexcept {
    std::string s = trim_copy(strip_quotes(hex_str));
    if (!s.empty() && s[0] == '#') {
        s.erase(s.begin());
    }
    if (s.size() == 3) {
        int r = hex_nibble(s[0]);
        int g = hex_nibble(s[1]);
        int b = hex_nibble(s[2]);
        if (r < 0 || g < 0 || b < 0) return false;
        out_col = IM_COL32(r * 17, g * 17, b * 17, 255);
        return true;
    }
    if (s.size() == 6 || s.size() == 8) {
        int r0 = hex_nibble(s[0]), r1 = hex_nibble(s[1]);
        int g0 = hex_nibble(s[2]), g1 = hex_nibble(s[3]);
        int b0 = hex_nibble(s[4]), b1 = hex_nibble(s[5]);
        if (r0 < 0 || r1 < 0 || g0 < 0 || g1 < 0 || b0 < 0 || b1 < 0) return false;
        int a = 255;
        if (s.size() == 8) {
            int a0 = hex_nibble(s[6]), a1 = hex_nibble(s[7]);
            if (a0 < 0 || a1 < 0) return false;
            a = a0 * 16 + a1;
        }
        out_col = IM_COL32(r0 * 16 + r1, g0 * 16 + g1, b0 * 16 + b1, a);
        return true;
    }
    return false;
}

ThemeDefinition ThemeRegistry::make_builtin_default(ThemeId id) {
    ThemeDefinition d{};
    d.is_builtin = true;

    switch (id) {
        case ThemeId::WinampRetro:
            d.id                    = "winamp_retro";
            d.name                  = "Winamp Retro (Green/Gold)";
            d.description           = "Classic phosphor-green and gold player aesthetic.";
            d.spectrogram_ramp      = SpectrogramRampId::Retro;
            d.bg_main               = IM_COL32(18,  20,  28,  255);
            d.bg_panel              = IM_COL32(26,  30,  42,  255);
            d.bg_content            = IM_COL32(26,  30,  42,  255);
            d.bg_content_alt        = IM_COL32(32,  37,  52,  255);
            d.bg_recessed           = IM_COL32(10,  14,  18,  255);
            d.bg_vis_canvas         = IM_COL32(10,  14,  18,  255);
            d.bg_header             = IM_COL32(36,  42,  58,  255);
            d.bg_active_tab         = IM_COL32(48,  62,  82,  255);
            d.bg_selection          = IM_COL32(48,  62,  82,  255);
            d.bg_popup              = IM_COL32(29,  34,  48,  255);
            d.border_strong         = IM_COL32(95,  115, 140, 255);
            d.border_subtle         = IM_COL32(60,  74,  94,  255);
            d.border_dashed         = IM_COL32(75,  105, 90,  255);
            d.text_primary          = IM_COL32(0,   245, 110, 255);
            d.text_secondary        = IM_COL32(165, 200, 175, 255);
            d.text_chrome           = d.text_primary;
            d.text_chrome_secondary = d.text_secondary;
            d.text_on_accent        = IM_COL32(10,  12,  16,  255);
            d.accent_primary        = IM_COL32(245, 185, 40,  255);
            d.accent_secondary      = IM_COL32(0,   215, 95,  255);
            d.vis_bar_low           = IM_COL32(0,   220, 85,  255);
            d.vis_bar_high          = IM_COL32(250, 195, 35,  255);
            d.vis_peak              = IM_COL32(255, 80,  60,  255);
            break;

        case ThemeId::AmberCrt:
            d.id                    = "amber_crt";
            d.name                  = "Amber CRT (Studio)";
            d.description           = "Warm monochrome amber phosphor broadcast console palette.";
            d.spectrogram_ramp      = SpectrogramRampId::Amber;
            d.bg_main               = IM_COL32(20,  16,  12,  255);
            d.bg_panel              = IM_COL32(28,  22,  16,  255);
            d.bg_content            = IM_COL32(28,  22,  16,  255);
            d.bg_content_alt        = IM_COL32(35,  27,  19,  255);
            d.bg_recessed           = IM_COL32(12,  9,   6,   255);
            d.bg_vis_canvas         = IM_COL32(12,  9,   6,   255);
            d.bg_header             = IM_COL32(42,  32,  22,  255);
            d.bg_active_tab         = IM_COL32(68,  48,  28,  255);
            d.bg_selection          = IM_COL32(68,  48,  28,  255);
            d.bg_popup              = IM_COL32(33,  25,  18,  255);
            d.border_strong         = IM_COL32(150, 105, 55,  255);
            d.border_subtle         = IM_COL32(90,  65,  35,  255);
            d.border_dashed         = IM_COL32(120, 85,  45,  255);
            d.text_primary          = IM_COL32(255, 180, 50,  255);
            d.text_secondary        = IM_COL32(195, 140, 75,  255);
            d.text_chrome           = d.text_primary;
            d.text_chrome_secondary = d.text_secondary;
            d.text_on_accent        = IM_COL32(18,  12,  6,   255);
            d.accent_primary        = IM_COL32(255, 145, 20,  255);
            d.accent_secondary      = IM_COL32(220, 110, 15,  255);
            d.vis_bar_low           = IM_COL32(235, 135, 20,  255);
            d.vis_bar_high          = IM_COL32(255, 210, 90,  255);
            d.vis_peak              = IM_COL32(255, 240, 180, 255);
            break;

        case ThemeId::WireframeLight:
            d.id                    = "wireframe_light";
            d.name                  = "Wireframe Light (Prototype)";
            d.description           = "Crisp daylight wireframe theme matching the UI prototype.";
            d.spectrogram_ramp      = SpectrogramRampId::Studio;
            d.light_content         = true;
            d.bg_main               = IM_COL32(252, 252, 250, 255);
            d.bg_panel              = IM_COL32(245, 245, 242, 255);
            d.bg_content            = IM_COL32(255, 255, 255, 255);
            d.bg_content_alt        = IM_COL32(244, 245, 242, 255);
            d.bg_recessed           = IM_COL32(255, 255, 255, 255);
            d.bg_vis_canvas         = IM_COL32(247, 247, 244, 255);
            d.bg_header             = IM_COL32(230, 230, 226, 255);
            d.bg_active_tab         = IM_COL32(210, 218, 230, 255);
            d.bg_selection          = IM_COL32(210, 218, 230, 255);
            d.bg_popup              = IM_COL32(248, 248, 246, 255);
            d.border_strong         = IM_COL32(15,  15,  15,  255);
            d.border_subtle         = IM_COL32(60,  60,  60,  255);
            d.border_dashed         = IM_COL32(85,  85,  85,  255);
            d.text_primary          = IM_COL32(15,  15,  15,  255);
            d.text_secondary        = IM_COL32(85,  85,  85,  255);
            d.text_chrome           = IM_COL32(15,  15,  15,  255);
            d.text_chrome_secondary = IM_COL32(74,  74,  74,  255);
            d.text_on_accent        = IM_COL32(255, 255, 255, 255);
            d.accent_primary        = IM_COL32(25,  95,  185, 255);
            d.accent_secondary      = IM_COL32(40,  135, 95,  255);
            d.vis_bar_low           = IM_COL32(27,  90,  166, 255);
            d.vis_bar_high          = IM_COL32(36,  143, 189, 255);
            d.vis_peak              = IM_COL32(200, 35,  35,  255);
            break;

        case ThemeId::Windows7Aero:
            d.id                    = "windows7_aero";
            d.name                  = "Windows 7 Aero (Glass)";
            d.description           = "Windows 7 Explorer Aero glass chrome with crisp Light Explorer content panes.";
            d.spectrogram_ramp      = SpectrogramRampId::Studio;
            d.light_content         = true;
            d.bg_main               = IM_COL32(22,  48,  74,  42);
            d.bg_panel              = IM_COL32(24,  54,  82,  34);
            d.bg_content            = IM_COL32(247, 251, 255, 250);
            d.bg_content_alt        = IM_COL32(236, 244, 252, 250);
            d.bg_recessed           = IM_COL32(233, 243, 252, 244);
            d.bg_vis_canvas         = IM_COL32(241, 247, 253, 255);
            d.bg_header             = IM_COL32(42,  90,  136, 112);
            d.bg_active_tab         = IM_COL32(75,  148, 214, 196);
            d.bg_selection          = IM_COL32(196, 229, 255, 255);
            d.bg_popup              = IM_COL32(248, 252, 255, 252);
            d.border_strong         = IM_COL32(22,  56,  92,  224);
            d.border_subtle         = IM_COL32(155, 184, 212, 200);
            d.border_dashed         = IM_COL32(127, 166, 200, 196);
            d.text_primary          = IM_COL32(19,  32,  48,  255);
            d.text_secondary        = IM_COL32(77,  101, 128, 255);
            d.text_chrome           = IM_COL32(246, 251, 255, 255);
            d.text_chrome_secondary = IM_COL32(212, 234, 253, 246);
            d.text_on_accent        = IM_COL32(11,  25,  40,  255);
            d.accent_primary        = IM_COL32(43,  146, 228, 255);
            d.accent_secondary      = IM_COL32(36,  176, 130, 255);
            d.vis_bar_low           = IM_COL32(26,  116, 200, 255);
            d.vis_bar_high          = IM_COL32(43,  168, 216, 255);
            d.vis_peak              = IM_COL32(217, 107, 24,  255);
            d.metrics.window_rounding    = 4.0f;
            d.metrics.child_rounding     = 3.0f;
            d.metrics.frame_rounding     = 4.0f;
            d.metrics.popup_rounding     = 5.0f;
            d.metrics.scrollbar_rounding = 5.0f;
            d.metrics.grab_rounding      = 4.0f;
            d.metrics.tab_rounding       = 3.0f;
            d.glass.translucent_window       = true;
            d.glass.compositor_blur          = true;
            d.glass.kawase_blur              = true;
            d.glass.allow_tint_presets       = true;
            d.glass.tint_r                   = 0.22f;
            d.glass.tint_g                   = 0.56f;
            d.glass.tint_b                   = 0.84f;
            d.glass.glass_opacity            = 0.62f;
            d.glass.ambient_cover_refraction = true;
            d.chrome.double_bevel            = true;
            d.chrome.glossy_headers          = true;
            d.chrome.diagonal_streaks        = true;
            d.chrome.text_halo               = true;
            break;

        case ThemeId::ClassicDark:
        default:
            d.id                    = "classic_dark";
            d.name                  = "Classic Dark (Pro Audio)";
            d.description           = "High-density dark studio theme with crisp cyan and emerald metering.";
            d.spectrogram_ramp      = SpectrogramRampId::Studio;
            break;
    }
    return d;
}

bool ThemeRegistry::parse_theme_ini(const std::string& ini_text,
                                    ThemeDefinition& io_def,
                                    std::string* out_error) {
    std::istringstream iss(ini_text);
    std::string raw_line;
    std::string section;

    bool set_bg_content     = false;
    bool set_bg_content_alt = false;
    bool set_bg_vis_canvas  = false;
    bool set_bg_selection   = false;
    bool set_bg_popup       = false;
    bool set_text_chrome    = false;
    bool set_text_chrome_2  = false;
    int  parsed_keys        = 0;

    while (std::getline(iss, raw_line)) {
        if (!raw_line.empty() && raw_line.back() == '\r') {
            raw_line.pop_back();
        }
        std::string line = trim_copy(raw_line);
        if (line.empty() || line[0] == ';' || line[0] == '#') {
            continue;
        }
        if (line.front() == '[' && line.back() == ']') {
            section = lower_copy(trim_copy(line.substr(1, line.size() - 2)));
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }

        std::string key = lower_copy(trim_copy(line.substr(0, eq)));
        std::string val = trim_copy(line.substr(eq + 1));
        // Strip inline ';' comment (preserve '#' for hex color literals)
        size_t semi = val.find(';');
        if (semi != std::string::npos) {
            val = trim_copy(val.substr(0, semi));
        }
        val = strip_quotes(val);
        if (key.empty()) continue;

        if (section == "meta") {
            if (key == "id")               { io_def.id = lower_copy(val); parsed_keys++; }
            else if (key == "name")        { io_def.name = val; parsed_keys++; }
            else if (key == "author")      { io_def.author = val; parsed_keys++; }
            else if (key == "description") { io_def.description = val; parsed_keys++; }
            else if (key == "light_content") {
                parse_bool_val(val, io_def.light_content);
                parsed_keys++;
            } else if (key == "spectrogram_ramp") {
                std::string r = lower_copy(val);
                if (r == "amber")       io_def.spectrogram_ramp = SpectrogramRampId::Amber;
                else if (r == "retro")  io_def.spectrogram_ramp = SpectrogramRampId::Retro;
                else if (r == "custom") io_def.spectrogram_ramp = SpectrogramRampId::Custom;
                else                    io_def.spectrogram_ramp = SpectrogramRampId::Studio;
                parsed_keys++;
            }
        } else if (section == "palette") {
            ImU32 col = 0;
            if (!parse_hex_color(val, col)) continue;
            parsed_keys++;
            if (key == "bg_main")                    io_def.bg_main = col;
            else if (key == "bg_panel")              io_def.bg_panel = col;
            else if (key == "bg_content")          { io_def.bg_content = col; set_bg_content = true; }
            else if (key == "bg_content_alt")      { io_def.bg_content_alt = col; set_bg_content_alt = true; }
            else if (key == "bg_recessed")           io_def.bg_recessed = col;
            else if (key == "bg_vis_canvas")       { io_def.bg_vis_canvas = col; set_bg_vis_canvas = true; }
            else if (key == "bg_header")             io_def.bg_header = col;
            else if (key == "bg_active_tab")         io_def.bg_active_tab = col;
            else if (key == "bg_selection")        { io_def.bg_selection = col; set_bg_selection = true; }
            else if (key == "bg_popup")            { io_def.bg_popup = col; set_bg_popup = true; }
            else if (key == "border_strong")         io_def.border_strong = col;
            else if (key == "border_subtle")         io_def.border_subtle = col;
            else if (key == "border_dashed")         io_def.border_dashed = col;
            else if (key == "text_primary")          io_def.text_primary = col;
            else if (key == "text_secondary")        io_def.text_secondary = col;
            else if (key == "text_chrome")         { io_def.text_chrome = col; set_text_chrome = true; }
            else if (key == "text_chrome_secondary") { io_def.text_chrome_secondary = col; set_text_chrome_2 = true; }
            else if (key == "text_on_accent")        io_def.text_on_accent = col;
            else if (key == "accent_primary")        io_def.accent_primary = col;
            else if (key == "accent_secondary")      io_def.accent_secondary = col;
            else if (key == "vis_bar_low")           io_def.vis_bar_low = col;
            else if (key == "vis_bar_high")          io_def.vis_bar_high = col;
            else if (key == "vis_peak")              io_def.vis_peak = col;
            else if (key == "spec_stop_0")           io_def.spec_stops[0] = col;
            else if (key == "spec_stop_1")           io_def.spec_stops[1] = col;
            else if (key == "spec_stop_2")           io_def.spec_stops[2] = col;
            else if (key == "spec_stop_3")           io_def.spec_stops[3] = col;
            else if (key == "spec_stop_4")           io_def.spec_stops[4] = col;
        } else if (section == "metrics") {
            auto& m = io_def.metrics;
            if (key == "window_rounding")         parse_float_val(val, 0.0f, 16.0f, m.window_rounding);
            else if (key == "child_rounding")     parse_float_val(val, 0.0f, 16.0f, m.child_rounding);
            else if (key == "frame_rounding")     parse_float_val(val, 0.0f, 16.0f, m.frame_rounding);
            else if (key == "popup_rounding")     parse_float_val(val, 0.0f, 16.0f, m.popup_rounding);
            else if (key == "scrollbar_rounding") parse_float_val(val, 0.0f, 16.0f, m.scrollbar_rounding);
            else if (key == "grab_rounding")      parse_float_val(val, 0.0f, 16.0f, m.grab_rounding);
            else if (key == "tab_rounding")       parse_float_val(val, 0.0f, 16.0f, m.tab_rounding);
            else if (key == "window_border_size") parse_float_val(val, 0.0f, 4.0f,  m.window_border_size);
            else if (key == "child_border_size")  parse_float_val(val, 0.0f, 4.0f,  m.child_border_size);
            else if (key == "frame_border_size")  parse_float_val(val, 0.0f, 4.0f,  m.frame_border_size);
            else if (key == "frame_pad_x")        parse_float_val(val, 1.0f, 16.0f, m.frame_pad_x);
            else if (key == "frame_pad_y")        parse_float_val(val, 1.0f, 12.0f, m.frame_pad_y);
            else if (key == "cell_pad_x")         parse_float_val(val, 1.0f, 16.0f, m.cell_pad_x);
            else if (key == "cell_pad_y")         parse_float_val(val, 1.0f, 12.0f, m.cell_pad_y);
            else if (key == "item_spacing_x")     parse_float_val(val, 1.0f, 16.0f, m.item_spacing_x);
            else if (key == "item_spacing_y")     parse_float_val(val, 1.0f, 12.0f, m.item_spacing_y);
            parsed_keys++;
        } else if (section == "glass") {
            auto& g = io_def.glass;
            if (key == "translucent_window")            parse_bool_val(val, g.translucent_window);
            else if (key == "compositor_blur")          parse_bool_val(val, g.compositor_blur);
            else if (key == "kawase_blur")              parse_bool_val(val, g.kawase_blur);
            else if (key == "allow_tint_presets")       parse_bool_val(val, g.allow_tint_presets);
            else if (key == "ambient_cover_refraction") parse_bool_val(val, g.ambient_cover_refraction);
            else if (key == "glass_opacity")            parse_float_val(val, 0.25f, 1.0f, g.glass_opacity);
            else if (key == "tint_color") {
                ImU32 tc = 0;
                if (parse_hex_color(val, tc)) {
                    ImVec4 fv = ImGui::ColorConvertU32ToFloat4(tc);
                    g.tint_r = fv.x;
                    g.tint_g = fv.y;
                    g.tint_b = fv.z;
                }
            }
            parsed_keys++;
        } else if (section == "chrome") {
            auto& c = io_def.chrome;
            if (key == "double_bevel")           parse_bool_val(val, c.double_bevel);
            else if (key == "glossy_headers")    parse_bool_val(val, c.glossy_headers);
            else if (key == "diagonal_streaks")  parse_bool_val(val, c.diagonal_streaks);
            else if (key == "text_halo")         parse_bool_val(val, c.text_halo);
            else if (key == "bevel_inner_color") parse_hex_color(val, c.bevel_inner_color);
            else if (key == "bevel_outer_color") parse_hex_color(val, c.bevel_outer_color);
            else if (key == "halo_color")        parse_hex_color(val, c.halo_color);
            parsed_keys++;
        }
    }

    // Derive sensible fallbacks for optional extended palette keys omitted by minimal custom themes
    if (!set_bg_content)     io_def.bg_content            = io_def.bg_panel;
    if (!set_bg_content_alt) io_def.bg_content_alt        = io_def.bg_content;
    if (!set_bg_vis_canvas)  io_def.bg_vis_canvas         = io_def.bg_recessed;
    if (!set_bg_selection)   io_def.bg_selection          = io_def.bg_active_tab;
    if (!set_bg_popup)       io_def.bg_popup              = io_def.bg_content;
    if (!set_text_chrome)    io_def.text_chrome           = io_def.text_primary;
    if (!set_text_chrome_2)  io_def.text_chrome_secondary = io_def.text_secondary;

    if (parsed_keys == 0) {
        if (out_error) *out_error = "No valid theme keys found in INI file.";
        return false;
    }
    return true;
}

bool ThemeRegistry::load_theme_file(const std::string& filepath,
                                    ThemeDefinition& out_def,
                                    std::string* out_error) {
    const std::filesystem::path fpath = fs_from_utf8(filepath);
    std::ifstream ifs(fpath);
    if (!ifs.is_open()) {
        if (out_error) *out_error = "Unable to open theme file: " + filepath;
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();

    out_def = make_builtin_default(ThemeId::ClassicDark);
    out_def.is_builtin  = false;
    out_def.source_path = filepath;
    out_def.id          = slug_from_filename(fpath);
    out_def.name        = fs_to_utf8(fpath.stem());

    if (!parse_theme_ini(oss.str(), out_def, out_error)) {
        return false;
    }
    if (out_def.id.empty()) {
        out_def.id = slug_from_filename(fpath);
    }
    if (out_def.name.empty()) {
        out_def.name = out_def.id;
    }
    return true;
}

ThemeRegistry& ThemeRegistry::instance() {
    static ThemeRegistry reg;
    return reg;
}

void ThemeRegistry::ensure_loaded() {
    if (!loaded_) {
        reload();
    }
}

void ThemeRegistry::scan_directory(const std::string& dir_path, bool mark_builtin) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path dp = fs_from_utf8(dir_path);
    if (dir_path.empty() || !fs::exists(dp, ec) || !fs::is_directory(dp, ec)) {
        return;
    }

    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(dp, fs::directory_options::skip_permission_denied, ec)) {
        if (ec) {
            ec.clear();
            continue;
        }
        if (!entry.is_regular_file(ec)) continue;
        if (lower_copy(fs_to_utf8(entry.path().extension())) == ".theme") {
            files.push_back(entry.path());
        }
    }
    std::sort(files.begin(), files.end());

    for (const auto& fp : files) {
        ThemeDefinition def;
        if (!load_theme_file(fs_to_utf8(fp), def)) {
            continue;
        }

        auto it = std::find_if(themes_.begin(), themes_.end(),
                               [&](const ThemeDefinition& existing) { return existing.id == def.id; });
        if (it != themes_.end()) {
            const bool keep_builtin = it->is_builtin || mark_builtin;
            *it = std::move(def);
            it->is_builtin = keep_builtin;
        } else {
            def.is_builtin = mark_builtin;
            themes_.push_back(std::move(def));
        }
    }
}

void ThemeRegistry::reload(const std::string& extra_dir) {
    themes_.clear();
    themes_.reserve(8);

    // 1. Seed all 5 compiled-in safe built-in defaults in canonical order
    themes_.push_back(make_builtin_default(ThemeId::ClassicDark));
    themes_.push_back(make_builtin_default(ThemeId::WinampRetro));
    themes_.push_back(make_builtin_default(ThemeId::AmberCrt));
    themes_.push_back(make_builtin_default(ThemeId::WireframeLight));
    themes_.push_back(make_builtin_default(ThemeId::Windows7Aero));

    // 2. Overlay bundled themes/*.theme
    scan_directory(bundled_themes_dir(), true);

    // 3. Dynamically load user custom themes from ~/.config/xcMusic/themes/
    scan_directory(user_themes_dir(), false);

    // 4. Optional caller-provided directory (e.g. verification/custom theme tests)
    if (!extra_dir.empty()) {
        scan_directory(extra_dir, false);
    }

    // Keep the 5 built-in themes pinned first; sort any user custom themes alphabetically by name
    if (themes_.size() > 5) {
        std::sort(themes_.begin() + 5, themes_.end(),
                  [](const ThemeDefinition& a, const ThemeDefinition& b) {
                      return lower_copy(a.name) < lower_copy(b.name);
                  });
    }

    loaded_ = true;
}

const ThemeDefinition* ThemeRegistry::find_by_id(const std::string& id) const noexcept {
    if (id.empty()) return nullptr;
    const std::string k = lower_copy(id);
    for (const auto& t : themes_) {
        if (t.id == k) return &t;
    }
    return nullptr;
}

const ThemeDefinition& ThemeRegistry::find_by_legacy_enum(ThemeId id) const noexcept {
    if (const ThemeDefinition* found = find_by_id(legacy_enum_to_key(id))) {
        return *found;
    }
    return themes_.front();
}

const ThemeDefinition& ThemeRegistry::resolve(const std::string& theme_key, ThemeId fallback_enum) const noexcept {
    if (!theme_key.empty()) {
        if (const ThemeDefinition* found = find_by_id(theme_key)) {
            return *found;
        }
    }
    return find_by_legacy_enum(fallback_enum);
}

} // namespace xcm
