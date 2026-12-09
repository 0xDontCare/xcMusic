#include "ui/headless_tui.hpp"

#include "audio/audio_engine.hpp"
#include "autodj/mixer.hpp"
#include "core/version.hpp"
#include "db/database.hpp"
#include "net/mini_json.hpp"
#include "net/qr_code.hpp"
#include "platform/platform_fs.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <sstream>
#include <thread>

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
#else
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace xcm {

namespace {

std::atomic<bool> g_headless_signal_stop{false};

#ifdef _WIN32
BOOL WINAPI win_console_ctrl_handler(DWORD ctrl_type) {
    if (ctrl_type == CTRL_C_EVENT ||
        ctrl_type == CTRL_BREAK_EVENT ||
        ctrl_type == CTRL_CLOSE_EVENT ||
        ctrl_type == CTRL_SHUTDOWN_EVENT) {
        g_headless_signal_stop.store(true, std::memory_order_release);
        return TRUE;
    }
    return FALSE;
}
#else
void posix_signal_handler(int /*sig*/) {
    g_headless_signal_stop.store(true, std::memory_order_release);
}
#endif

std::string make_progress_bar(double elapsed, double duration, int width) {
    width = std::clamp(width, 10, 60);
    const double ratio = (duration > 0.01) ? std::clamp(elapsed / duration, 0.0, 1.0) : 0.0;
    const int filled = static_cast<int>(ratio * static_cast<double>(width));
    std::string bar;
    bar.reserve(static_cast<size_t>(width + 2));
    bar.push_back('[');
    for (int i = 0; i < width; ++i) {
        if (i < filled) bar.push_back('=');
        else if (i == filled) bar.push_back('>');
        else bar.push_back('-');
    }
    bar.push_back(']');
    return bar;
}

std::string truncate_pad(const std::string& s, int max_w) {
    if (max_w <= 0) return {};
    if (static_cast<int>(s.size()) <= max_w) return s;
    if (max_w <= 3) return s.substr(0, static_cast<size_t>(max_w));
    return s.substr(0, static_cast<size_t>(max_w - 3)) + "...";
}

std::string timestamp_hms() {
    const std::time_t t = std::time(nullptr);
    std::tm tm_val{};
#ifdef _WIN32
    localtime_s(&tm_val, &t);
#else
    localtime_r(&t, &tm_val);
#endif
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", tm_val.tm_hour, tm_val.tm_min, tm_val.tm_sec);
    return buf;
}

enum class TuiKeyKind : uint8_t {
    None = 0,
    Char,
    F5,
    Enter,
    Escape,
    Backspace,
    CtrlC
};

struct TuiKeyEvent {
    TuiKeyKind kind = TuiKeyKind::None;
    char       ch   = 0;
};

#ifdef _WIN32

class Win32ConsoleGuard {
public:
    explicit Win32ConsoleGuard(bool interactive) : interactive_(interactive) {
        if (interactive_) {
            HANDLE ci = CreateFileW(L"CONIN$",
                                    GENERIC_READ | GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    nullptr,
                                    OPEN_EXISTING,
                                    0,
                                    nullptr);
            if (ci != INVALID_HANDLE_VALUE) {
                h_in_    = ci;
                owns_in_ = true;
            }
            HANDLE co = CreateFileW(L"CONOUT$",
                                    GENERIC_READ | GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    nullptr,
                                    OPEN_EXISTING,
                                    0,
                                    nullptr);
            if (co != INVALID_HANDLE_VALUE) {
                h_out_    = co;
                owns_out_ = true;
            }
        }
        if (!h_in_ || h_in_ == INVALID_HANDLE_VALUE)   h_in_  = GetStdHandle(STD_INPUT_HANDLE);
        if (!h_out_ || h_out_ == INVALID_HANDLE_VALUE) h_out_ = GetStdHandle(STD_OUTPUT_HANDLE);

        if (interactive_ && h_in_ && h_in_ != INVALID_HANDLE_VALUE &&
            GetConsoleMode(h_in_, &orig_in_mode_)) {
            has_orig_in_ = true;
            set_raw_input_mode();
        }
        if (interactive_ && h_out_ && h_out_ != INVALID_HANDLE_VALUE) {
            CONSOLE_CURSOR_INFO cci{};
            if (GetConsoleCursorInfo(h_out_, &cci)) {
                orig_cursor_ = cci;
                has_cursor_  = true;
                cci.bVisible = FALSE;
                SetConsoleCursorInfo(h_out_, &cci);
            }
            CONSOLE_SCREEN_BUFFER_INFO csbi{};
            if (GetConsoleScreenBufferInfo(h_out_, &csbi)) {
                orig_attr_ = csbi.wAttributes;
            }
            clear_screen();
        }
    }

    ~Win32ConsoleGuard() {
        restore();
        if (owns_in_ && h_in_ && h_in_ != INVALID_HANDLE_VALUE) {
            CloseHandle(h_in_);
            h_in_ = nullptr;
        }
        if (owns_out_ && h_out_ && h_out_ != INVALID_HANDLE_VALUE) {
            CloseHandle(h_out_);
            h_out_ = nullptr;
        }
    }

    void set_raw_input_mode() {
        if (!has_orig_in_ || !h_in_ || h_in_ == INVALID_HANDLE_VALUE) return;
        DWORD raw_mode = orig_in_mode_;
        // Disable QuickEdit & mouse selection so clicking the cmd.exe window cannot freeze output!
        raw_mode &= ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_MOUSE_INPUT | ENABLE_QUICK_EDIT_MODE);
        raw_mode |= (ENABLE_PROCESSED_INPUT | ENABLE_EXTENDED_FLAGS);
        SetConsoleMode(h_in_, raw_mode);
    }

    void set_cooked_line_mode(bool cooked) {
        if (!has_orig_in_ || !h_in_ || h_in_ == INVALID_HANDLE_VALUE) return;
        if (cooked) {
            SetConsoleMode(h_in_, orig_in_mode_);
            if (has_cursor_) {
                CONSOLE_CURSOR_INFO cci = orig_cursor_;
                cci.bVisible = TRUE;
                SetConsoleCursorInfo(h_out_, &cci);
            }
        } else {
            set_raw_input_mode();
            if (has_cursor_) {
                CONSOLE_CURSOR_INFO cci = orig_cursor_;
                cci.bVisible = FALSE;
                SetConsoleCursorInfo(h_out_, &cci);
            }
        }
    }

    void restore() {
        if (restored_) return;
        restored_ = true;
        if (has_orig_in_ && h_in_ && h_in_ != INVALID_HANDLE_VALUE) {
            SetConsoleMode(h_in_, orig_in_mode_);
        }
        if (h_out_ && h_out_ != INVALID_HANDLE_VALUE) {
            if (has_cursor_) {
                SetConsoleCursorInfo(h_out_, &orig_cursor_);
                SetConsoleTextAttribute(h_out_, orig_attr_);
            }
            if (interactive_) {
                CONSOLE_SCREEN_BUFFER_INFO csbi{};
                if (GetConsoleScreenBufferInfo(h_out_, &csbi)) {
                    const SHORT target_row = std::min<SHORT>(
                        static_cast<SHORT>(std::max<int>(0, csbi.dwSize.Y - 1)),
                        std::max<SHORT>(csbi.srWindow.Top, last_drawn_row_));
                    COORD end_pos{0, target_row};
                    SetConsoleCursorPosition(h_out_, end_pos);
                }
                write_text("\r\n");
            }
        }
    }

    int cols() const {
        if (h_out_ && h_out_ != INVALID_HANDLE_VALUE) {
            CONSOLE_SCREEN_BUFFER_INFO csbi{};
            if (GetConsoleScreenBufferInfo(h_out_, &csbi)) {
                return std::max(60, static_cast<int>(csbi.srWindow.Right - csbi.srWindow.Left + 1));
            }
        }
        return 80;
    }

    void write_text(const std::string& utf8) {
        if (utf8.empty()) return;
        if (h_out_ && h_out_ != INVALID_HANDLE_VALUE) {
            const std::wstring w = utf8_to_wide(utf8);
            DWORD written = 0;
            if (WriteConsoleW(h_out_, w.c_str(), static_cast<DWORD>(w.size()), &written, nullptr)) {
                return;
            }
        }
        std::fwrite(utf8.data(), 1, utf8.size(), stdout);
        std::fflush(stdout);
    }

    void clear_screen() {
        if (!h_out_ || h_out_ == INVALID_HANDLE_VALUE) return;
        CONSOLE_SCREEN_BUFFER_INFO csbi{};
        if (!GetConsoleScreenBufferInfo(h_out_, &csbi)) return;
        const DWORD cells = static_cast<DWORD>(csbi.dwSize.X) * static_cast<DWORD>(csbi.dwSize.Y);
        COORD home{0, 0};
        DWORD written = 0;
        FillConsoleOutputCharacterW(h_out_, L' ', cells, home, &written);
        FillConsoleOutputAttribute(h_out_, orig_attr_, cells, home, &written);
        SetConsoleCursorPosition(h_out_, home);
        last_drawn_row_ = 0;
    }

    void draw_screen(const std::string& text) {
        if (!h_out_ || h_out_ == INVALID_HANDLE_VALUE) return;
        CONSOLE_SCREEN_BUFFER_INFO csbi{};
        if (!GetConsoleScreenBufferInfo(h_out_, &csbi)) return;
        const int width = std::max(40, static_cast<int>(csbi.srWindow.Right - csbi.srWindow.Left + 1));
        const int max_rows = std::max(20, static_cast<int>(csbi.srWindow.Bottom - csbi.srWindow.Top + 1));

        std::istringstream iss(text);
        std::string line;
        SHORT row = csbi.srWindow.Top;
        while (row < csbi.srWindow.Top + max_rows && std::getline(iss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::wstring wline = utf8_to_wide(line);
            if (static_cast<int>(wline.size()) > width - 1) {
                wline.resize(static_cast<size_t>(width - 1));
            } else {
                wline.append(static_cast<size_t>(width - 1 - static_cast<int>(wline.size())), L' ');
            }
            COORD pos{csbi.srWindow.Left, row};
            DWORD written = 0;
            WriteConsoleOutputCharacterW(h_out_, wline.c_str(), static_cast<DWORD>(wline.size()), pos, &written);
            ++row;
        }
        last_drawn_row_ = row;
        // Blank remaining lines to prevent stale residue
        std::wstring blank(static_cast<size_t>(width - 1), L' ');
        while (row < csbi.srWindow.Top + max_rows) {
            COORD pos{csbi.srWindow.Left, row};
            DWORD written = 0;
            WriteConsoleOutputCharacterW(h_out_, blank.c_str(), static_cast<DWORD>(blank.size()), pos, &written);
            ++row;
        }
    }

    TuiKeyEvent poll_key(int wait_ms) {
        TuiKeyEvent ev{};
        if (!h_in_ || h_in_ == INVALID_HANDLE_VALUE) {
            if (wait_ms > 0) Sleep(static_cast<DWORD>(wait_ms));
            return ev;
        }
        if (WaitForSingleObject(h_in_, static_cast<DWORD>(std::max(0, wait_ms))) != WAIT_OBJECT_0) {
            return ev;
        }
        // Drain focus/mouse/resize/key-up records so a single real keypress is never delayed behind noise
        DWORD avail = 0;
        while (GetNumberOfConsoleInputEvents(h_in_, &avail) && avail > 0) {
            INPUT_RECORD rec{};
            DWORD nread = 0;
            if (!ReadConsoleInputW(h_in_, &rec, 1, &nread) || nread == 0) break;
            if (rec.EventType != KEY_EVENT || !rec.Event.KeyEvent.bKeyDown) continue;

            const WORD vk = rec.Event.KeyEvent.wVirtualKeyCode;
            const WCHAR uc = rec.Event.KeyEvent.uChar.UnicodeChar;
            const DWORD ctrl = rec.Event.KeyEvent.dwControlKeyState;
            const bool ctrl_down = ((ctrl & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) != 0);

            if (uc == 3 || (ctrl_down && (vk == 'C' || vk == 'c'))) {
                ev.kind = TuiKeyKind::CtrlC;
                return ev;
            }
            if (vk == VK_F5)     { ev.kind = TuiKeyKind::F5; return ev; }
            if (vk == VK_ESCAPE) { ev.kind = TuiKeyKind::Escape; return ev; }
            if (vk == VK_RETURN) { ev.kind = TuiKeyKind::Enter; return ev; }
            if (vk == VK_BACK)   { ev.kind = TuiKeyKind::Backspace; return ev; }
            if (uc >= 32 && uc < 127) {
                ev.kind = TuiKeyKind::Char;
                ev.ch   = static_cast<char>(uc);
                return ev;
            }
        }
        return ev;
    }

    std::string prompt_line(const char* prompt) {
        set_cooked_line_mode(true);
        write_text(prompt ? prompt : "");
        std::string res;
        if (h_in_ && h_in_ != INVALID_HANDLE_VALUE) {
            wchar_t wbuf[256] = {0};
            DWORD nread = 0;
            if (ReadConsoleW(h_in_, wbuf, 255, &nread, nullptr) && nread > 0) {
                res = wide_to_utf8(std::wstring(wbuf, nread));
            }
        } else {
            char buf[256] = {0};
            if (std::fgets(buf, sizeof(buf), stdin)) {
                res = buf;
            }
        }
        while (!res.empty() && (res.back() == '\n' || res.back() == '\r')) res.pop_back();
        set_cooked_line_mode(false);
        return res;
    }

private:
    bool                interactive_    = false;
    bool                has_orig_in_    = false;
    bool                has_cursor_     = false;
    bool                restored_       = false;
    bool                owns_in_        = false;
    bool                owns_out_       = false;
    HANDLE              h_in_           = nullptr;
    HANDLE              h_out_          = nullptr;
    DWORD               orig_in_mode_   = 0;
    CONSOLE_CURSOR_INFO orig_cursor_{};
    WORD                orig_attr_      = 7;
    SHORT               last_drawn_row_ = 0;
};

#else

class PosixConsoleGuard {
public:
    explicit PosixConsoleGuard(bool interactive) : interactive_(interactive) {
        if (interactive_ && ::tcgetattr(STDIN_FILENO, &orig_termios_) == 0) {
            has_orig_ = true;
            set_raw_mode(true);
            std::fputs("\x1b[?25l\x1b[2J\x1b[H", stdout);
            std::fflush(stdout);
        }
    }

    ~PosixConsoleGuard() {
        restore();
    }

    void set_raw_mode(bool raw) {
        if (!has_orig_) return;
        if (raw) {
            termios t = orig_termios_;
            t.c_lflag &= static_cast<tcflag_t>(~(ICANON | ECHO));
            t.c_cc[VMIN]  = 0;
            t.c_cc[VTIME] = 0;
            ::tcsetattr(STDIN_FILENO, TCSANOW, &t);
            std::fputs("\x1b[?25l", stdout);
            std::fflush(stdout);
        } else {
            ::tcsetattr(STDIN_FILENO, TCSANOW, &orig_termios_);
            std::fputs("\x1b[?25h", stdout);
            std::fflush(stdout);
        }
    }

    void restore() {
        if (restored_) return;
        restored_ = true;
        if (has_orig_) {
            ::tcsetattr(STDIN_FILENO, TCSANOW, &orig_termios_);
            std::fputs("\x1b[?25h\x1b[0m\n", stdout);
            std::fflush(stdout);
        }
    }

    int cols() const {
        winsize ws{};
        if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col >= 40) {
            return static_cast<int>(ws.ws_col);
        }
        return 80;
    }

    void clear_screen() {
        std::fputs("\x1b[2J\x1b[H", stdout);
        std::fflush(stdout);
    }

    void write_text(const std::string& utf8) {
        if (utf8.empty()) return;
        std::fwrite(utf8.data(), 1, utf8.size(), stdout);
        std::fflush(stdout);
    }

    void draw_screen(const std::string& text) {
        std::string frame;
        frame.reserve(text.size() + 256);
        frame += "\x1b[H";
        std::istringstream iss(text);
        std::string line;
        while (std::getline(iss, line)) {
            frame += line;
            frame += "\x1b[K\n";
        }
        frame += "\x1b[J";
        std::fwrite(frame.data(), 1, frame.size(), stdout);
        std::fflush(stdout);
    }

    TuiKeyEvent poll_key(int wait_ms) {
        TuiKeyEvent ev{};
        pollfd pfd{};
        pfd.fd     = STDIN_FILENO;
        pfd.events = POLLIN;
        const int pr = ::poll(&pfd, 1, std::max(0, wait_ms));
        if (pr <= 0 || !(pfd.revents & POLLIN)) return ev;

        unsigned char b = 0;
        if (::read(STDIN_FILENO, &b, 1) != 1) return ev;

        if (b == 3) { ev.kind = TuiKeyKind::CtrlC; return ev; }
        if (b == '\r' || b == '\n') { ev.kind = TuiKeyKind::Enter; return ev; }
        if (b == 127 || b == 8) { ev.kind = TuiKeyKind::Backspace; return ev; }
        if (b == 27) {
            // Check for escape sequence (e.g., F5 = ESC [ 1 5 ~)
            pollfd epfd{};
            epfd.fd     = STDIN_FILENO;
            epfd.events = POLLIN;
            if (::poll(&epfd, 1, 15) > 0) {
                char seq[8] = {0};
                const ssize_t n = ::read(STDIN_FILENO, seq, sizeof(seq) - 1);
                if (n >= 4 && std::strncmp(seq, "[15~", 4) == 0) {
                    ev.kind = TuiKeyKind::F5;
                    return ev;
                }
                return ev; // Ignore unhandled arrow/fn escape sequences cleanly
            }
            ev.kind = TuiKeyKind::Escape;
            return ev;
        }
        if (b >= 32 && b < 127) {
            ev.kind = TuiKeyKind::Char;
            ev.ch   = static_cast<char>(b);
        }
        return ev;
    }

    std::string prompt_line(const char* prompt) {
        set_raw_mode(false);
        std::printf("%s", prompt);
        std::fflush(stdout);
        char buf[256] = {0};
        std::string res;
        if (std::fgets(buf, sizeof(buf), stdin)) {
            res = buf;
            while (!res.empty() && (res.back() == '\n' || res.back() == '\r')) res.pop_back();
        }
        set_raw_mode(true);
        return res;
    }

private:
    bool    interactive_ = false;
    bool    has_orig_    = false;
    bool    restored_    = false;
    termios orig_termios_{};
};

#endif

} // namespace

// =============================================================================
// Headless <-> GUI State Handoff Serialization & Application
// =============================================================================
std::string serialize_handoff_state(const HeadlessHandoffState& st) {
    net::JsonValue obj = net::JsonValue::make_object();
    obj.set_str("db_path", st.db_path);
    obj.set_int("playback_status", st.playback_status);
    obj.set_double("elapsed_sec", st.elapsed_sec);
    obj.set_int("active_queue_pos", st.active_queue_pos);
    obj.set_uint("active_track_id", st.active_track_id);
    obj.set_str("active_filepath", st.active_filepath);
    obj.set_bool("shuffle", st.shuffle_enabled);
    obj.set_int("repeat_mode", st.repeat_mode);
    obj.set_bool("autodj_enabled", st.autodj_enabled);
    obj.set_int("autodj_source_idx", st.autodj_source_idx);
    obj.set_bool("autodj_allow_fx", st.autodj_allow_fx);
    obj.set_bool("ms_enabled", st.music_square_en);
    obj.set_double("ms_valence", static_cast<double>(st.ms_valence));
    obj.set_double("ms_arousal", static_cast<double>(st.ms_arousal));
    obj.set_double("ms_sharpness", static_cast<double>(st.ms_sharpness));
    obj.set_bool("broadcast_active", st.broadcast_active);
    obj.set_int("radio_port_override", static_cast<int>(st.radio_port_override));
    obj.set_str("radio_public_url", st.radio_public_url);
    obj.set_bool("mute_local_speakers", st.mute_local_speakers);
    obj.set_str("radio_bind_address", st.radio_bind_address);
    obj.set_int("radio_active_port", static_cast<int>(st.radio_active_port));
    obj.set_int("radio_bitrate_kbps", st.radio_bitrate_kbps);
    obj.set_bool("radio_public_stream", st.radio_public_stream);
    obj.set_int("radio_tls_mode", st.radio_tls_mode);
    return obj.dump();
}

HeadlessHandoffState parse_handoff_state(const std::string& json_str) {
    HeadlessHandoffState st{};
    net::JsonValue obj;
    if (!net::JsonValue::parse(json_str, obj) || !obj.is_object()) {
        return st;
    }
    st.valid               = true;
    st.db_path             = obj.get_str("db_path");
    st.playback_status     = static_cast<int>(obj.get_int64("playback_status", 0));
    st.elapsed_sec         = std::max(0.0, obj.get_double("elapsed_sec", 0.0));
    st.active_queue_pos    = static_cast<int>(obj.get_int64("active_queue_pos", 0));
    st.active_track_id     = obj.get_uint64("active_track_id", 0);
    st.active_filepath     = obj.get_str("active_filepath");
    st.shuffle_enabled     = obj.get_bool("shuffle", false);
    st.repeat_mode         = std::clamp(static_cast<int>(obj.get_int64("repeat_mode", 1)), 0, 2);
    st.autodj_enabled      = obj.get_bool("autodj_enabled", false);
    st.autodj_source_idx   = std::clamp(static_cast<int>(obj.get_int64("autodj_source_idx", 0)), 0, 2);
    st.autodj_allow_fx     = obj.get_bool("autodj_allow_fx", true);
    st.music_square_en     = obj.get_bool("ms_enabled", false);
    st.ms_valence          = std::clamp(static_cast<float>(obj.get_double("ms_valence", 0.5)), 0.0f, 1.0f);
    st.ms_arousal          = std::clamp(static_cast<float>(obj.get_double("ms_arousal", 0.5)), 0.0f, 1.0f);
    st.ms_sharpness        = std::clamp(static_cast<float>(obj.get_double("ms_sharpness", 0.35)), 0.0f, 1.0f);
    st.broadcast_active    = obj.get_bool("broadcast_active", false);
    st.radio_port_override = static_cast<uint16_t>(std::clamp<int64_t>(obj.get_int64("radio_port_override", 0), 0, 65535));
    st.radio_public_url    = obj.get_str("radio_public_url");
    st.mute_local_speakers = obj.get_bool("mute_local_speakers", false);
    st.radio_bind_address  = obj.get_str("radio_bind_address");
    st.radio_active_port   = static_cast<uint16_t>(std::clamp<int64_t>(obj.get_int64("radio_active_port", 0), 0, 65535));
    st.radio_bitrate_kbps  = static_cast<int>(obj.get_int64("radio_bitrate_kbps", 0));
    st.radio_public_stream = obj.get_bool("radio_public_stream", true);
    st.radio_tls_mode      = std::clamp(static_cast<int>(obj.get_int64("radio_tls_mode", 0)), 0, 2);
    return st;
}

HeadlessHandoffState capture_handoff_state_from_ui(const UiState& state,
                                                   const std::string& db_path,
                                                   uint16_t radio_port_override,
                                                   const std::string& radio_public_url) {
    HeadlessHandoffState st{};
    st.valid               = true;
    st.db_path             = db_path;
    st.playback_status     = static_cast<int>(state.playback_status);
    st.elapsed_sec         = state.elapsed_sec;
    st.active_queue_pos    = state.active_queue_pos;
    if (const UiTrack* cur = state.current_track()) {
        st.active_track_id = cur->track_id;
        st.active_filepath = cur->filepath;
    }
    st.shuffle_enabled     = state.shuffle_enabled;
    st.repeat_mode         = static_cast<int>(state.repeat_mode);
    st.autodj_enabled      = state.autodj_enabled;
    st.autodj_source_idx   = state.autodj_source_idx;
    st.autodj_allow_fx     = state.autodj_allow_fx_transitions;
    st.music_square_en     = state.music_square_bias.enabled;
    st.ms_valence          = state.music_square_bias.target_valence;
    st.ms_arousal          = state.music_square_bias.target_arousal;
    st.ms_sharpness        = state.music_square_bias.sharpness;
    st.broadcast_active    = state.radio_service.is_broadcasting();
    st.radio_port_override = radio_port_override;
    st.radio_public_url    = radio_public_url;
    st.mute_local_speakers = state.mute_local_speakers;
    const DbRadioConfig rcfg = state.radio_service.get_config_snapshot();
    st.radio_bind_address  = rcfg.bind_address;
    st.radio_active_port   = state.radio_service.is_broadcasting() ? state.radio_service.bound_port() : rcfg.port;
    st.radio_bitrate_kbps  = rcfg.bitrate_kbps;
    st.radio_public_stream = rcfg.public_stream;
    st.radio_tls_mode      = rcfg.tls_mode;
    return st;
}

void apply_handoff_state_to_ui(UiState& state, const HeadlessHandoffState& st) {
    if (!st.valid) return;

    state.shuffle_enabled = st.shuffle_enabled;
    state.repeat_mode     = static_cast<RepeatMode>(std::clamp(st.repeat_mode, 0, 2));
    state.set_local_speakers_muted(st.mute_local_speakers);

    if (st.radio_port_override != 0 || !st.radio_public_url.empty()) {
        state.radio_service.apply_cli_overrides(st.radio_port_override, st.radio_public_url);
        state.sync_radio_ui_buffers_from_config();
    }

    // Align queue position with transferred active track if present
    int target_qpos = -1;
    if (st.active_queue_pos >= 0 &&
        st.active_queue_pos < static_cast<int>(state.queue_track_indices.size())) {
        const int tidx = state.queue_track_indices[static_cast<size_t>(st.active_queue_pos)];
        if (tidx >= 0 && tidx < static_cast<int>(state.all_tracks.size())) {
            const auto& t = state.all_tracks[static_cast<size_t>(tidx)];
            if ((st.active_track_id == 0 || t.track_id == st.active_track_id) &&
                (st.active_filepath.empty() || t.filepath == st.active_filepath)) {
                target_qpos = st.active_queue_pos;
            }
        }
    }
    if (target_qpos < 0 && (st.active_track_id != 0 || !st.active_filepath.empty())) {
        for (size_t qi = 0; qi < state.queue_track_indices.size(); ++qi) {
            const int tidx = state.queue_track_indices[qi];
            if (tidx < 0 || tidx >= static_cast<int>(state.all_tracks.size())) continue;
            const auto& t = state.all_tracks[static_cast<size_t>(tidx)];
            if ((st.active_track_id != 0 && t.track_id == st.active_track_id) ||
                (!st.active_filepath.empty() && t.filepath == st.active_filepath)) {
                target_qpos = static_cast<int>(qi);
                break;
            }
        }
    }
    if (target_qpos >= 0) {
        state.active_queue_pos   = target_qpos;
        state.selected_queue_pos = target_qpos;
    } else if (st.active_queue_pos >= 0 &&
               st.active_queue_pos < static_cast<int>(state.queue_track_indices.size())) {
        state.active_queue_pos   = st.active_queue_pos;
        state.selected_queue_pos = st.active_queue_pos;
    }

    // Restore playback state & exact position seamlessly
    if (st.playback_status == static_cast<int>(PlaybackStatus::Playing) ||
        st.playback_status == static_cast<int>(PlaybackStatus::Paused)) {
        const bool resume_play = (st.playback_status == static_cast<int>(PlaybackStatus::Playing));
        if (target_qpos >= 0 || (!state.queue_track_indices.empty() && st.active_filepath.empty())) {
            state.load_active_queue_track(resume_play);
            if (st.elapsed_sec > 0.05) {
                state.transport_seek(st.elapsed_sec);
            }
            if (!resume_play) {
                state.playback_status = PlaybackStatus::Paused;
            }
        } else if (!st.active_filepath.empty()) {
            state.play_external_file(st.active_filepath);
            if (st.elapsed_sec > 0.05) {
                state.transport_seek(st.elapsed_sec);
            }
            if (!resume_play && state.playback_status == PlaybackStatus::Playing) {
                state.transport_pause_toggle();
            }
        }
    }

    // Restore AutoDJ & Music Squares state
    state.set_autodj_source(st.autodj_source_idx);
    state.set_autodj_allow_fx_transitions(st.autodj_allow_fx);
    state.set_music_square_bias(st.music_square_en, st.ms_valence, st.ms_arousal, st.ms_sharpness, true);
    if (st.autodj_enabled) {
        state.set_autodj_enabled(true);
    }

    // Publish track metadata snapshot before starting broadcast so the initial Ogg BOS/Tags page
    // immediately carries the transferred track title/artist.
    state.sync_radio_catalog_snapshot();
    state.sync_radio_now_playing_snapshot(false);

    // Resume Live Radio broadcast on the same port/sessions if headless was broadcasting
    // (briefly retry bind in case the OS kernel takes a few ms to release the headless socket).
    if (st.broadcast_active) {
        if (!st.radio_bind_address.empty() && st.radio_bitrate_kbps > 0) {
            DbRadioConfig cfg = state.radio_service.get_config_snapshot();
            bool cfg_changed = false;
            if (cfg.bind_address != st.radio_bind_address) { cfg.bind_address = st.radio_bind_address; cfg_changed = true; }
            if (st.radio_port_override == 0 && st.radio_active_port != 0 && cfg.port != st.radio_active_port) {
                cfg.port = st.radio_active_port;
                cfg_changed = true;
            }
            if (cfg.bitrate_kbps != st.radio_bitrate_kbps) { cfg.bitrate_kbps = st.radio_bitrate_kbps; cfg_changed = true; }
            if (cfg.public_stream != st.radio_public_stream) { cfg.public_stream = st.radio_public_stream; cfg_changed = true; }
            if (cfg.tls_mode != st.radio_tls_mode) { cfg.tls_mode = st.radio_tls_mode; cfg_changed = true; }
            if (cfg_changed) {
                state.radio_service.update_config(cfg, false, nullptr);
            }
        }
        std::string err;
        bool resumed = false;
        for (int attempt = 0; attempt < 15; ++attempt) {
            err.clear();
            if (state.radio_service.start_broadcast(&err)) {
                resumed = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        state.sync_radio_ui_buffers_from_config();
        if (!resumed) {
            state.radio_ui_status_msg = "Handoff broadcast resume failed: " + err;
        } else {
            state.radio_ui_status_msg = "Transferred active Live Radio session from headless mode.";
        }
    }
    state.sync_radio_catalog_snapshot();
    state.sync_radio_now_playing_snapshot(true);
    state.library_status_msg = st.broadcast_active && state.radio_service.is_broadcasting()
                                   ? "Transferred playback & Live Radio session seamlessly from headless mode."
                                   : "Transferred playback session seamlessly from headless mode.";
}

// =============================================================================
// Headless TUI Formatter & Main Loop
// =============================================================================
bool HeadlessTui::is_stdin_stdout_tty() {
#ifdef _WIN32
    HANDLE h_in  = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE h_out = GetStdHandle(STD_OUTPUT_HANDLE);
    auto is_pipe_or_file = [](HANDLE h) -> bool {
        if (!h || h == INVALID_HANDLE_VALUE) return false;
        const DWORD ft = GetFileType(h);
        return (ft == FILE_TYPE_PIPE || ft == FILE_TYPE_DISK);
    };
    if (is_pipe_or_file(h_in) || is_pipe_or_file(h_out)) {
        return false;
    }
    DWORD in_mode = 0, out_mode = 0;
    if (h_in && h_in != INVALID_HANDLE_VALUE &&
        h_out && h_out != INVALID_HANDLE_VALUE &&
        GetConsoleMode(h_in, &in_mode) != 0 &&
        GetConsoleMode(h_out, &out_mode) != 0) {
        return true;
    }
    // After AttachConsole()/AllocConsole() in a SUBSYSTEM:WINDOWS binary, verify CONIN$/CONOUT$ directly
    if (GetConsoleWindow() != nullptr) {
        HANDLE ci = CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        HANDLE co = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        const bool ok = (ci != INVALID_HANDLE_VALUE && co != INVALID_HANDLE_VALUE &&
                         GetConsoleMode(ci, &in_mode) != 0 && GetConsoleMode(co, &out_mode) != 0);
        if (ci != INVALID_HANDLE_VALUE) CloseHandle(ci);
        if (co != INVALID_HANDLE_VALUE) CloseHandle(co);
        return ok;
    }
    return false;
#else
    return (::isatty(STDIN_FILENO) != 0) && (::isatty(STDOUT_FILENO) != 0);
#endif
}

std::string HeadlessTui::format_dashboard_text(const UiState& state,
                                               int cols,
                                               const std::string& status_banner) {
    const int w = std::clamp(cols, 68, 120);
    const std::string sep(static_cast<size_t>(w - 1), '-');
    std::ostringstream out;

    const std::string sink_name = state.audio_engine
                                      ? state.audio_engine->active_backend_name()
                                      : "Offline";
    const std::string spk_lbl   = state.mute_local_speakers ? "MUTED" : "ON";
    const int sink_budget       = std::max(14, w - 44 - static_cast<int>(spk_lbl.size()));
    out << "xcMusic " << XCMUSIC_VERSION_STRING << " [HEADLESS] | Sink: "
        << truncate_pad(sink_name, sink_budget) << " | Spk: " << spk_lbl << "\n";
    out << sep << "\n";

    // Now Playing
    const char* play_lbl = (state.playback_status == PlaybackStatus::Playing)
                               ? "PLAYING"
                               : (state.playback_status == PlaybackStatus::Paused ? "PAUSED" : "STOPPED");
    const UiTrack* cur = state.current_track();
    if (cur) {
        out << "NOW PLAYING [" << play_lbl << "]: "
            << truncate_pad(cur->artist + " - " + cur->title, w - 26) << "\n";
        out << "  Album: " << truncate_pad(cur->album, w - 42)
            << "  |  Src: " << cur->source_label()
            << "  |  " << cur->codec_type;
        if (cur->bpm > 1.0f) {
            char bpm_buf[32];
            std::snprintf(bpm_buf, sizeof(bpm_buf), "  %.1f BPM (%s)",
                          cur->bpm, UiState::camelot_key_name(cur->camelot_key));
            out << bpm_buf;
        }
        out << "\n";
        const int bar_w = std::clamp(w - 28, 16, 48);
        out << "  " << make_progress_bar(state.elapsed_sec, cur->duration_sec, bar_w)
            << "  " << UiState::format_time_mmss(state.elapsed_sec)
            << " / " << UiState::format_time_mmss(cur->duration_sec) << "\n";
    } else {
        out << "NOW PLAYING [" << play_lbl << "]: (No active track)\n";
        out << "  Add audio files via CLI or pair a companion device to control playback.\n";
    }

    // Playback / AutoDJ / Music Squares
    const char* rep_lbl = (state.repeat_mode == RepeatMode::Off)
                              ? "Off"
                              : (state.repeat_mode == RepeatMode::One ? "One" : "All");
    out << "MODES: Shuffle=" << (state.shuffle_enabled ? "ON" : "OFF")
        << "  Repeat=" << rep_lbl
        << "  AutoDJ=" << (state.autodj_enabled ? "ON" : (state.autodj_pool_status.ready ? "Ready" : "Off"))
        << "  MusicSq=" << (state.music_square_bias.enabled ? "ON" : "OFF");
    if (state.music_square_bias.enabled) {
        char ms_buf[48];
        std::snprintf(ms_buf, sizeof(ms_buf), " (V=%.2f A=%.2f S=%.2f)",
                      state.music_square_bias.target_valence,
                      state.music_square_bias.target_arousal,
                      state.music_square_bias.sharpness);
        out << ms_buf;
    }
    out << "\n";
    out << sep << "\n";

    // Live Radio Broadcast & LAN Peers
    const DbRadioConfig rcfg = state.radio_service.get_config_snapshot();
    const bool live = state.radio_service.is_broadcasting();
    const auto peers = state.lan_service.list_paired_peers_status();
    int online_peers = 0;
    for (const auto& p : peers) {
        if (p.online) ++online_peers;
    }
    out << "LIVE RADIO: " << (live ? "[ON AIR]" : "[OFFLINE]")
        << "  " << (rcfg.public_stream ? "Public" : "Private")
        << "  " << rcfg.bitrate_kbps << "kbps"
        << "  | Listeners=" << state.radio_service.active_listener_count()
        << "  | LAN Peers=" << online_peers << "/" << peers.size() << "\n";
    if (live) {
        out << "  Stream URL : " << state.radio_service.effective_stream_url() << "\n";
        out << "  Web Player : " << state.radio_service.effective_base_url() << "/  (bind "
            << rcfg.bind_address << ":" << state.radio_service.bound_port() << ")\n";
        const auto fw = state.radio_service.get_firewall_status();
        if (rcfg.bind_address != "127.0.0.1" && fw.can_configure && !fw.verified_working && !fw.cli_fix_cmd.empty()) {
            out << "  Firewall   : " << truncate_pad("If blocked on LAN -> " + fw.cli_fix_cmd, w - 16) << "\n";
        }
    } else {
        out << "  Press [B] to start Live Radio broadcast on port " << rcfg.port << "\n";
    }
    out << sep << "\n";

    // Queue Summary
    out << "ACTIVE QUEUE (" << state.queue_track_indices.size() << " tracks, Library: "
        << state.all_tracks.size() << " tracks):\n";
    if (state.queue_track_indices.empty()) {
        out << "  (Queue is empty)\n";
    } else {
        const int total_q = static_cast<int>(state.queue_track_indices.size());
        const int start_q = std::max(0, state.active_queue_pos - 1);
        const int end_q   = std::min(total_q, start_q + 4);
        for (int qi = start_q; qi < end_q; ++qi) {
            const int tidx = state.queue_track_indices[static_cast<size_t>(qi)];
            if (tidx < 0 || tidx >= static_cast<int>(state.all_tracks.size())) continue;
            const auto& t = state.all_tracks[static_cast<size_t>(tidx)];
            const bool is_act = (!state.has_cached_active_track && qi == state.active_queue_pos);
            char row[160];
            std::snprintf(row, sizeof(row), "  %s %3d. %s - %s [%s]",
                          is_act ? ">>" : "  ",
                          qi + 1,
                          t.artist.c_str(),
                          t.title.c_str(),
                          UiState::format_time_mmss(t.duration_sec).c_str());
            out << truncate_pad(row, w - 2) << "\n";
        }
    }
    out << sep << "\n";

    // Event Log
    out << "EVENTS:\n";
    const auto evs = state.radio_service.recent_events(5);
    if (evs.empty()) {
        out << "  (No recent radio/system events)\n";
    } else {
        for (const auto& e : evs) {
            out << "  [" << UiState::format_timestamp(e.timestamp_unix) << "] "
                << truncate_pad(e.message, w - 24) << "\n";
        }
    }
    if (!status_banner.empty()) {
        out << "STATUS: " << truncate_pad(status_banner, w - 10) << "\n";
    }
    out << sep << "\n";
    out << "[Space]Play/Pause [S]Stop [N/P]Next/Prev [M]Shuf [R]Rep [A]AutoDJ [B]Radio\n";
    out << "[L]MuteSpk [I/F5]Rescan [U]New User+QR [K]Users/Revoke [Q]Quit\n";
    return out.str();
}

int HeadlessTui::run(AudioEngine* audio,
                     DatabaseManager* db,
                     SingleInstanceGuard* single_instance,
                     const HeadlessOptions& opts,
                     std::atomic<bool>* external_stop) {
    g_headless_signal_stop.store(false, std::memory_order_release);

#ifdef _WIN32
    SetConsoleCtrlHandler(win_console_ctrl_handler, TRUE);
#else
    auto prev_sigint  = std::signal(SIGINT,  posix_signal_handler);
    auto prev_sigterm = std::signal(SIGTERM, posix_signal_handler);
#endif

    const bool interactive = !opts.non_interactive && is_stdin_stdout_tty();

    if (audio) {
        // Zero FFT / visualizer CPU in headless mode
        audio->set_visualizer_active(false);
    }

    UiState state;
    state.init_defaults(audio, db);

    if (opts.radio_port != 0 || !opts.public_url.empty()) {
        state.radio_service.apply_cli_overrides(opts.radio_port, opts.public_url);
        state.sync_radio_ui_buffers_from_config();
    }

    // Enqueue optional CLI audio paths
    if (!opts.launch_paths.empty()) {
        std::vector<std::string> files;
        for (const auto& p : opts.launch_paths) {
            std::error_code ec;
            if (std::filesystem::is_directory(fs_from_utf8(p), ec)) {
                state.add_directory_to_queue(p);
            } else if (std::filesystem::is_regular_file(fs_from_utf8(p), ec)) {
                files.push_back(p);
            }
        }
        if (!files.empty()) {
            state.add_files_to_queue(files);
        }
        if (!state.queue_track_indices.empty()) {
            state.queue_jump_to(0);
        }
    }

    std::string status_banner;
    const DbRadioConfig rcfg = state.radio_service.get_config_snapshot();
    if (opts.auto_broadcast || rcfg.radio_enabled) {
        std::string err;
        if (state.radio_service.start_broadcast(&err)) {
            status_banner = "Live Radio broadcasting at " + state.radio_service.effective_stream_url();
        } else {
            status_banner = "Failed to start Live Radio: " + err;
        }
    }

    // Headless -> GUI state transfer coordination (runs state capture safely on THIS main loop thread!)
    std::mutex              handoff_mtx;
    std::condition_variable handoff_cv;
    bool                    handoff_requested = false;
    bool                    handoff_done      = false;
    std::string             handoff_json_out;
    std::atomic<bool>       quit_requested{false};

    if (single_instance) {
        single_instance->set_handoff_callback([&]() -> std::string {
            std::unique_lock<std::mutex> lk(handoff_mtx);
            handoff_requested = true;
            handoff_cv.wait_for(lk, std::chrono::milliseconds(3000), [&]() { return handoff_done; });
            return handoff_json_out.empty() ? "{}" : handoff_json_out;
        });
    }

    if (!interactive) {
        std::printf("[%s] xcMusic %s headless daemon started (Sink: %s, Library: %zu tracks)\n",
                    timestamp_hms().c_str(),
                    XCMUSIC_VERSION_STRING,
                    audio ? audio->active_backend_name().c_str() : "None",
                    state.all_tracks.size());
        if (state.radio_service.is_broadcasting()) {
            std::printf("[%s] Live Radio ON AIR: %s (Web Listener: %s/)\n",
                        timestamp_hms().c_str(),
                        state.radio_service.effective_stream_url().c_str(),
                        state.radio_service.effective_base_url().c_str());
            const auto fw = state.radio_service.get_firewall_status();
            const DbRadioConfig lcfg = state.radio_service.get_config_snapshot();
            if (lcfg.bind_address != "127.0.0.1" && fw.can_configure && !fw.verified_working && !fw.cli_fix_cmd.empty()) {
                std::printf("[%s] Linux Firewall Hint: if LAN devices cannot connect, run: %s\n",
                            timestamp_hms().c_str(), fw.cli_fix_cmd.c_str());
            }
        }
        std::fflush(stdout);
    }

#ifdef _WIN32
    Win32ConsoleGuard console(interactive);
#else
    PosixConsoleGuard console(interactive);
#endif

    auto last_tick_tp   = std::chrono::steady_clock::now();
    auto last_draw_tp   = last_tick_tp - std::chrono::seconds(1);
    size_t last_log_idx = 0;

    auto should_exit = [&]() -> bool {
        return quit_requested.load(std::memory_order_acquire) ||
               g_headless_signal_stop.load(std::memory_order_acquire) ||
               (external_stop && external_stop->load(std::memory_order_acquire));
    };

    while (!should_exit()) {
        const auto now = std::chrono::steady_clock::now();
        const double dt = std::clamp(
            std::chrono::duration<double>(now - last_tick_tp).count(), 0.001, 0.25);
        last_tick_tp = now;

        state.tick(dt);

        // Process pending GUI takeover handoff safely on main thread
        {
            std::lock_guard<std::mutex> lk(handoff_mtx);
            if (handoff_requested && !handoff_done) {
                const HeadlessHandoffState hs = capture_handoff_state_from_ui(
                    state, opts.db_path, opts.radio_port, opts.public_url);
                state.save_session_to_db(true);
                handoff_json_out = serialize_handoff_state(hs);
                handoff_done     = true;
                quit_requested.store(true, std::memory_order_release);
                handoff_cv.notify_all();
                if (!interactive) {
                    std::printf("[%s] GUI instance requested takeover — transferring state and exiting.\n",
                                timestamp_hms().c_str());
                    std::fflush(stdout);
                }
                break;
            }
        }

        if (interactive) {
            if (now - last_draw_tp >= std::chrono::milliseconds(180)) {
                last_draw_tp = now;
                console.draw_screen(format_dashboard_text(state, console.cols(), status_banner));
            }

            const TuiKeyEvent kev = console.poll_key(50);
            if (kev.kind == TuiKeyKind::CtrlC) {
                quit_requested.store(true, std::memory_order_release);
                break;
            } else if (kev.kind == TuiKeyKind::F5) {
                state.trigger_library_rescan();
                status_banner = "Library rescan started...";
                last_draw_tp -= std::chrono::seconds(1);
            } else if (kev.kind == TuiKeyKind::Char) {
                const char up = static_cast<char>(std::toupper(static_cast<unsigned char>(kev.ch)));
                if (kev.ch == ' ') {
                    state.transport_play_pause_toggle();
                    status_banner = (state.playback_status == PlaybackStatus::Playing) ? "Playing" : "Paused";
                } else if (up == 'Q') {
                    quit_requested.store(true, std::memory_order_release);
                    break;
                } else if (up == 'S') {
                    state.transport_stop();
                    status_banner = "Stopped";
                } else if (up == 'N') {
                    state.transport_next();
                    status_banner = "Next track";
                } else if (up == 'P') {
                    state.transport_prev();
                    status_banner = "Previous track";
                } else if (up == 'M') {
                    state.shuffle_enabled = !state.shuffle_enabled;
                    state.reset_shuffle_history();
                    state.mark_session_dirty();
                    status_banner = state.shuffle_enabled ? "Shuffle ON" : "Shuffle OFF";
                } else if (up == 'R') {
                    state.repeat_mode = static_cast<RepeatMode>((static_cast<int>(state.repeat_mode) + 1) % 3);
                    state.mark_session_dirty();
                    status_banner = "Repeat mode changed";
                } else if (up == 'A') {
                    if (state.toggle_autodj_enabled()) {
                        status_banner = state.autodj_enabled ? "AutoDJ ON" : "AutoDJ OFF";
                    } else {
                        status_banner = "AutoDJ blocked: " + state.autodj_pool_status.block_reason;
                    }
                } else if (up == 'B') {
                    if (state.radio_service.is_broadcasting()) {
                        state.radio_service.stop_broadcast();
                        status_banner = "Live Radio stopped.";
                    } else {
                        std::string err;
                        if (state.radio_service.start_broadcast(&err)) {
                            status_banner = "Live Radio ON AIR: " + state.radio_service.effective_stream_url();
                        } else {
                            status_banner = "Broadcast error: " + err;
                        }
                    }
                } else if (up == 'L') {
                    state.set_local_speakers_muted(!state.mute_local_speakers);
                    status_banner = state.mute_local_speakers ? "Local speakers MUTED" : "Local speakers UNMUTED";
                } else if (up == 'I') {
                    state.trigger_library_rescan();
                    status_banner = "Library rescan started...";
                } else if (up == 'U') {
                    console.clear_screen();
                    console.write_text("=== Create Companion User & Pairing QR ===\n\n");
                    const std::string uname = console.prompt_line("Username (empty to cancel): ");
                    if (!uname.empty()) {
                        const std::string ctrl_s = console.prompt_line("Allow Remote Control? [Y/n]: ");
                        const std::string dl_s   = console.prompt_line("Allow Track Downloads (opt-in)? [y/N]: ");
                        const bool can_ctrl = ctrl_s.empty() || std::tolower(static_cast<unsigned char>(ctrl_s[0])) != 'n';
                        const bool can_dl   = !dl_s.empty() && std::tolower(static_cast<unsigned char>(dl_s[0])) == 'y';

                        net::RadioPairingTicket tk;
                        std::string err;
                        if (state.radio_service.create_user_and_pairing_ticket(uname, can_ctrl, can_dl, tk, &err)) {
                            console.clear_screen();
                            std::ostringstream oss;
                            oss << "=== Pairing Ticket for '" << tk.username << "' (valid 10 min, single use) ===\n"
                                << "Pairing Code : " << tk.code << "\n"
                                << "Pairing URI  : " << tk.pair_uri << "\n\n";
                            if (tk.qr.valid()) {
#ifdef _WIN32
                                oss << net::render_qr_ascii(tk.qr, 2, false);
#else
                                oss << net::render_qr_unicode_halfblocks(tk.qr, 2, true);
#endif
                            }
                            oss << "\nPress any key to return to dashboard...";
                            console.write_text(oss.str());
                            while (!should_exit()) {
                                if (console.poll_key(100).kind != TuiKeyKind::None) break;
                            }
                            status_banner = "Created pairing code " + tk.code + " for '" + tk.username + "'";
                        } else {
                            status_banner = "User error: " + err;
                        }
                    }
                    console.clear_screen();
                } else if (up == 'K') {
                    console.clear_screen();
                    std::ostringstream oss;
                    oss << "=== Companion Users & Revocation ===\n\n";
                    const auto users = state.radio_service.list_users();
                    if (users.empty()) {
                        oss << "  (No users created yet. Press [U] from dashboard to create one.)\n";
                    } else {
                        for (size_t i = 0; i < users.size(); ++i) {
                            const auto& u = users[i];
                            char urow[256];
                            std::snprintf(urow, sizeof(urow),
                                          "  [%zu] %-18s  Ctrl=%s  Dl=%s  Devices=%d  Status=%s\n",
                                          i + 1,
                                          u.username.c_str(),
                                          u.can_control ? "Yes" : "No ",
                                          u.can_download ? "Yes" : "No ",
                                          u.active_sessions,
                                          u.revoked ? "REVOKED" : "Active");
                            oss << urow;
                        }
                    }
                    oss << "\n";
                    console.write_text(oss.str());
                    const std::string choice = console.prompt_line(
                        "Enter user # to toggle Revoke/Restore (or blank to return): ");
                    if (!choice.empty()) {
                        const int idx = std::atoi(choice.c_str()) - 1;
                        if (idx >= 0 && idx < static_cast<int>(users.size())) {
                            const auto& u = users[static_cast<size_t>(idx)];
                            state.radio_service.set_user_revoked(u.user_id, !u.revoked);
                            status_banner = std::string(u.revoked ? "Restored user '" : "Revoked user '") +
                                            u.username + "'";
                        }
                    }
                    console.clear_screen();
                }
                last_draw_tp -= std::chrono::seconds(1);
            }
        } else {
            // Non-interactive daemon mode: print new radio events cleanly to stdout
            const auto evs = state.radio_service.recent_events(32);
            if (evs.size() > last_log_idx) {
                for (size_t i = last_log_idx; i < evs.size(); ++i) {
                    std::printf("[%s] %s\n",
                                UiState::format_timestamp(evs[i].timestamp_unix).c_str(),
                                evs[i].message.c_str());
                }
                std::fflush(stdout);
                last_log_idx = evs.size();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
        }
    }

    if (single_instance) {
        single_instance->set_handoff_callback(nullptr);
    }

    // Flush dirty session/queue and tear down background workers deterministically
    state.save_session_to_db(true);
    state.stop_background_workers();

    console.restore();

    if (!interactive) {
        std::printf("[%s] xcMusic headless daemon stopped cleanly.\n", timestamp_hms().c_str());
        std::fflush(stdout);
    }

#ifdef _WIN32
    SetConsoleCtrlHandler(win_console_ctrl_handler, FALSE);
#else
    std::signal(SIGINT,  prev_sigint);
    std::signal(SIGTERM, prev_sigterm);
#endif
    return 0;
}

} // namespace xcm
