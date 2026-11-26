#include "mpris/mpris_service.h"
#include "platform/platform_desktop.hpp"
#include "platform/platform_fs.hpp"
#include "core/app_paths.hpp"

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
#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace {

constexpr UINT  WM_XCM_TRAYICON       = WM_APP + 0x41;
constexpr UINT  WM_XCM_LOOPBACK_TEST  = WM_APP + 0x42;
constexpr UINT  kTrayIconUid          = 1001u;
constexpr size_t kMaxCmdQueue         = 64u;

// Context menu command IDs
enum TrayMenuCmd : UINT {
    IDM_RESTORE_WINDOW = 2001,
    IDM_PLAY_PAUSE     = 2002,
    IDM_STOP           = 2003,
    IDM_NEXT_TRACK     = 2004,
    IDM_PREV_TRACK     = 2005,
    IDM_TOGGLE_AUTODJ  = 2006,
    IDM_QUIT_APP       = 2007
};

// Taskbar thumbnail toolbar button IDs (ITaskbarList3)
enum ThumbBtnId : UINT {
    IDTB_PREV       = 3001,
    IDTB_PLAY_PAUSE = 3002,
    IDTB_NEXT       = 3003
};

// Global hotkey IDs
enum HotkeyId : int {
    HK_MEDIA_PLAY_PAUSE = 4001,
    HK_MEDIA_STOP       = 4002,
    HK_MEDIA_NEXT       = 4003,
    HK_MEDIA_PREV       = 4004
};

HICON create_procedural_glyph_icon(int kind, int size_px) {
    // kind: 0 = app speaker/note badge, 1 = |<< Prev, 2 = Play/Pause, 3 = >>| Next
    const int sz = std::clamp(size_px, 16, 32);
    BITMAPV5HEADER bi{};
    bi.bV5Size        = sizeof(bi);
    bi.bV5Width       = sz;
    bi.bV5Height      = -sz; // Top-down
    bi.bV5Planes      = 1;
    bi.bV5BitCount    = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask     = 0x00FF0000;
    bi.bV5GreenMask   = 0x0000FF00;
    bi.bV5BlueMask    = 0x000000FF;
    bi.bV5AlphaMask   = 0xFF000000;

    void* bits = nullptr;
    HDC dc = GetDC(nullptr);
    HBITMAP color_bmp = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, dc);
    if (!color_bmp || !bits) {
        if (color_bmp) DeleteObject(color_bmp);
        return nullptr;
    }

    auto* px = static_cast<uint32_t*>(bits);
    std::memset(px, 0, static_cast<size_t>(sz * sz) * sizeof(uint32_t));

    auto put = [&](int x, int y, uint32_t argb) {
        if (x >= 0 && x < sz && y >= 0 && y < sz) {
            px[y * sz + x] = argb;
        }
    };

    if (kind == 0) {
        // Crisp dark-cyan rounded audio badge with twin equalizer bars
        for (int y = 1; y < sz - 1; ++y) {
            for (int x = 1; x < sz - 1; ++x) {
                put(x, y, 0xFF142436u);
            }
        }
        for (int i = 1; i < sz - 1; ++i) {
            put(i, 1, 0xFF2B92E4u);
            put(i, sz - 2, 0xFF2B92E4u);
            put(1, i, 0xFF2B92E4u);
            put(sz - 2, i, 0xFF2B92E4u);
        }
        const int b1 = sz / 4;
        const int b2 = sz / 2;
        const int b3 = (sz * 3) / 4 - 1;
        for (int y = sz / 3; y < sz - 3; ++y) {
            put(b1, y, 0xFF38E4AEu);
            put(b1 + 1, y, 0xFF38E4AEu);
        }
        for (int y = 3; y < sz - 3; ++y) {
            put(b2, y, 0xFF56C8FFu);
            put(b2 + 1, y, 0xFF56C8FFu);
        }
        for (int y = sz / 2 - 1; y < sz - 3; ++y) {
            put(b3, y, 0xFFFFC842u);
            put(b3 + 1, y, 0xFFFFC842u);
        }
    } else if (kind == 1) {
        // |<< Previous
        const int mid = sz / 2;
        for (int y = 4; y < sz - 4; ++y) {
            put(3, y, 0xFFFFFFFFu);
            put(4, y, 0xFFFFFFFFu);
        }
        for (int dx = 0; dx <= mid - 3; ++dx) {
            for (int dy = -dx; dy <= dx; ++dy) {
                put(6 + dx, mid + dy, 0xFFFFFFFFu);
            }
        }
    } else if (kind == 2) {
        // |> Play triangle
        const int mid = sz / 2;
        for (int dx = 0; dx <= mid - 2; ++dx) {
            int span = (mid - 3) - dx;
            for (int dy = -span; dy <= span; ++dy) {
                put(5 + dx, mid + dy, 0xFFFFFFFFu);
            }
        }
    } else {
        // >>| Next
        const int mid = sz / 2;
        for (int dx = 0; dx <= mid - 3; ++dx) {
            int span = (mid - 3) - dx;
            for (int dy = -span; dy <= span; ++dy) {
                put(4 + dx, mid + dy, 0xFFFFFFFFu);
            }
        }
        for (int y = 4; y < sz - 4; ++y) {
            put(sz - 5, y, 0xFFFFFFFFu);
            put(sz - 4, y, 0xFFFFFFFFu);
        }
    }

    HBITMAP mask_bmp = CreateBitmap(sz, sz, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon    = TRUE;
    ii.hbmMask  = mask_bmp;
    ii.hbmColor = color_bmp;
    HICON icon  = CreateIconIndirect(&ii);

    if (mask_bmp) DeleteObject(mask_bmp);
    DeleteObject(color_bmp);
    return icon;
}

HICON load_app_tray_icon() {
    // 1. Try embedded EXE resource icon ID 101 first
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    HICON res_ico = static_cast<HICON>(LoadImageW(
        hinst, MAKEINTRESOURCEW(101), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
    if (res_ico) return res_ico;

    // 2. Try assets/icons/xcmusic.ico next to executable or repo root
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path exe_dir = xcm::fs_from_utf8(xcm::executable_directory());
    const fs::path candidates[] = {
        exe_dir / L"assets" / L"icons" / L"xcmusic.ico",
        exe_dir.parent_path() / L"assets" / L"icons" / L"xcmusic.ico",
        fs::path(L"assets") / L"icons" / L"xcmusic.ico"
    };
    for (const auto& c : candidates) {
        if (fs::is_regular_file(c, ec)) {
            HICON file_ico = static_cast<HICON>(LoadImageW(
                nullptr, c.c_str(), IMAGE_ICON,
                GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_LOADFROMFILE));
            if (file_ico) return file_ico;
        }
    }

    // 3. Crisp procedural fallback icon (always succeeds in headless CTest suites)
    return create_procedural_glyph_icon(0, std::max(16, GetSystemMetrics(SM_CXSMICON)));
}

} // namespace

struct xcm_mpris_service {
    HWND                msg_hwnd         = nullptr;
    HWND                main_hwnd        = nullptr;
    HICON               tray_icon        = nullptr;
    HICON               thumb_icons[3]   = {nullptr, nullptr, nullptr};
    ITaskbarList3*      taskbar_list     = nullptr;
    UINT                msg_taskbar_created     = 0;
    UINT                msg_taskbar_btn_created = 0;
    bool                com_initialized  = false;
    bool                tray_added       = false;
    bool                thumb_added      = false;
    bool                hotkeys_active   = false;
    bool                state_initialized= false;

    xcm_mpris_state_t   last_state{};
    std::wstring        cached_tooltip;

    xcm_mpris_command_t queue[kMaxCmdQueue]{};
    size_t              q_head           = 0;
    size_t              q_count          = 0;
};

namespace {

void push_cmd(xcm_mpris_service_t* svc, xcm_mpris_cmd_type_t type,
              int64_t i64 = 0, double f64 = 0.0, int32_t i32 = 0) {
    if (!svc || type == XCM_MPRIS_CMD_NONE) return;
    if (svc->q_count >= kMaxCmdQueue) {
        // Drop oldest if saturated
        svc->q_head = (svc->q_head + 1u) % kMaxCmdQueue;
        svc->q_count--;
    }
    const size_t slot = (svc->q_head + svc->q_count) % kMaxCmdQueue;
    xcm_mpris_command_t& c = svc->queue[slot];
    std::memset(&c, 0, sizeof(c));
    c.type    = type;
    c.arg_i64 = i64;
    c.arg_f64 = f64;
    c.arg_i32 = i32;
    svc->q_count++;
}

bool handle_appcommand(xcm_mpris_service_t* svc, LPARAM lparam) {
    if (!svc) return false;
    const int cmd = GET_APPCOMMAND_LPARAM(lparam);
    switch (cmd) {
        case APPCOMMAND_MEDIA_PLAY_PAUSE:
            push_cmd(svc, XCM_MPRIS_CMD_PLAY_PAUSE);
            return true;
        case APPCOMMAND_MEDIA_PLAY:
            push_cmd(svc, XCM_MPRIS_CMD_PLAY);
            return true;
        case APPCOMMAND_MEDIA_PAUSE:
            push_cmd(svc, XCM_MPRIS_CMD_PAUSE);
            return true;
        case APPCOMMAND_MEDIA_STOP:
            push_cmd(svc, XCM_MPRIS_CMD_STOP);
            return true;
        case APPCOMMAND_MEDIA_NEXTTRACK:
            push_cmd(svc, XCM_MPRIS_CMD_NEXT);
            return true;
        case APPCOMMAND_MEDIA_PREVIOUSTRACK:
            push_cmd(svc, XCM_MPRIS_CMD_PREV);
            return true;
        case APPCOMMAND_VOLUME_UP:
            push_cmd(svc, XCM_MPRIS_CMD_VOLUME_DELTA, 0, +0.05);
            return true;
        case APPCOMMAND_VOLUME_DOWN:
            push_cmd(svc, XCM_MPRIS_CMD_VOLUME_DELTA, 0, -0.05);
            return true;
        default:
            return false;
    }
}

std::wstring build_tray_tooltip(const xcm_mpris_state_t& st) {
    std::string utf8_tip = "xcMusic";
    if (st.title[0] != '\0') {
        const char* status_tag = (st.playback_status == 1) ? "Playing"
                                 : ((st.playback_status == 2) ? "Paused" : "Stopped");
        utf8_tip += " [";
        utf8_tip += status_tag;
        utf8_tip += "] ";
        if (st.artist[0] != '\0') {
            utf8_tip += st.artist;
            utf8_tip += " - ";
        }
        utf8_tip += st.title;
    }
    std::wstring w = xcm::utf8_to_wide(utf8_tip);
    if (w.size() >= 127u) {
        w.resize(124u);
        w += L"...";
    }
    return w;
}

bool register_or_update_tray_icon(xcm_mpris_service_t* svc, bool force_add) {
    if (!svc || !svc->msg_hwnd || !svc->tray_icon) return false;

    NOTIFYICONDATAW nid{};
    nid.cbSize           = sizeof(nid);
    nid.hWnd             = svc->msg_hwnd;
    nid.uID              = kTrayIconUid;
    nid.uFlags           = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_XCM_TRAYICON;
    nid.hIcon            = svc->tray_icon;

    const std::wstring tip = svc->cached_tooltip.empty() ? L"xcMusic" : svc->cached_tooltip;
    wcsncpy(nid.szTip, tip.c_str(), (sizeof(nid.szTip) / sizeof(wchar_t)) - 1u);

    if (!svc->tray_added || force_add) {
        if (Shell_NotifyIconW(NIM_ADD, &nid)) {
            svc->tray_added = true;
            return true;
        }
        // Might already exist; try modify
        if (Shell_NotifyIconW(NIM_MODIFY, &nid)) {
            svc->tray_added = true;
            return true;
        }
        return false;
    }
    return Shell_NotifyIconW(NIM_MODIFY, &nid) != FALSE;
}

void show_tray_context_menu(xcm_mpris_service_t* svc) {
    if (!svc || !svc->msg_hwnd) return;
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    std::wstring track_hdr = L"xcMusic — Stopped";
    if (svc->last_state.title[0] != '\0') {
        std::string hdr_u8;
        if (svc->last_state.artist[0] != '\0') {
            hdr_u8 = std::string(svc->last_state.artist) + " — " + svc->last_state.title;
        } else {
            hdr_u8 = svc->last_state.title;
        }
        track_hdr = xcm::utf8_to_wide(hdr_u8);
        if (track_hdr.size() > 64u) {
            track_hdr.resize(61u);
            track_hdr += L"...";
        }
    }

    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, track_hdr.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_RESTORE_WINDOW, L"Restore / Focus Window");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_PLAY_PAUSE,
                (svc->last_state.playback_status == 1) ? L"Pause" : L"Play");
    AppendMenuW(menu, MF_STRING, IDM_STOP,       L"Stop");
    AppendMenuW(menu, MF_STRING, IDM_PREV_TRACK, L"Previous Track");
    AppendMenuW(menu, MF_STRING, IDM_NEXT_TRACK, L"Next Track");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (svc->last_state.autodj_enabled ? MF_CHECKED : MF_UNCHECKED),
                IDM_TOGGLE_AUTODJ, L"AutoDJ Mixing Engine");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_QUIT_APP, L"Quit xcMusic");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(svc->msg_hwnd);
    UINT picked = static_cast<UINT>(TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, pt.x, pt.y, 0, svc->msg_hwnd, nullptr));
    PostMessageW(svc->msg_hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);

    switch (picked) {
        case IDM_RESTORE_WINDOW: push_cmd(svc, XCM_MPRIS_CMD_RAISE_WINDOW);  break;
        case IDM_PLAY_PAUSE:     push_cmd(svc, XCM_MPRIS_CMD_PLAY_PAUSE);    break;
        case IDM_STOP:           push_cmd(svc, XCM_MPRIS_CMD_STOP);          break;
        case IDM_NEXT_TRACK:     push_cmd(svc, XCM_MPRIS_CMD_NEXT);          break;
        case IDM_PREV_TRACK:     push_cmd(svc, XCM_MPRIS_CMD_PREV);          break;
        case IDM_TOGGLE_AUTODJ:  push_cmd(svc, XCM_MPRIS_CMD_TOGGLE_AUTODJ); break;
        case IDM_QUIT_APP:       push_cmd(svc, XCM_MPRIS_CMD_QUIT);          break;
        default: break;
    }
}

void ensure_taskbar_thumb_buttons(xcm_mpris_service_t* svc) {
    if (!svc || !svc->main_hwnd) return;
    if (!svc->taskbar_list) {
        void* raw_tb = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_ITaskbarList3, &raw_tb)) && raw_tb) {
            svc->taskbar_list = static_cast<ITaskbarList3*>(raw_tb);
            svc->taskbar_list->HrInit();
        }
    }
    if (!svc->taskbar_list || svc->thumb_added) return;

    const int ico_sz = std::max(16, GetSystemMetrics(SM_CXSMICON));
    for (int i = 0; i < 3; ++i) {
        if (!svc->thumb_icons[i]) {
            svc->thumb_icons[i] = create_procedural_glyph_icon(i + 1, ico_sz);
        }
    }

    THUMBBUTTON btns[3]{};
    const UINT ids[3]           = {IDTB_PREV, IDTB_PLAY_PAUSE, IDTB_NEXT};
    const wchar_t* tips[3]      = {L"Previous Track", L"Play / Pause", L"Next Track"};
    for (int i = 0; i < 3; ++i) {
        btns[i].dwMask  = THB_ICON | THB_TOOLTIP | THB_FLAGS;
        btns[i].iId     = ids[i];
        btns[i].hIcon   = svc->thumb_icons[i];
        btns[i].dwFlags = THBF_ENABLED;
        wcsncpy(btns[i].szTip, tips[i], (sizeof(btns[i].szTip) / sizeof(wchar_t)) - 1u);
    }

    if (SUCCEEDED(svc->taskbar_list->ThumbBarAddButtons(svc->main_hwnd, 3, btns))) {
        svc->thumb_added = true;
    }
}

void sync_taskbar_progress(xcm_mpris_service_t* svc) {
    if (!svc || !svc->main_hwnd || !svc->taskbar_list) return;
    const xcm_mpris_state_t& st = svc->last_state;
    if (st.playback_status == 0 || st.length_us <= 0) {
        svc->taskbar_list->SetProgressState(svc->main_hwnd, TBPF_NOPROGRESS);
        return;
    }
    svc->taskbar_list->SetProgressState(
        svc->main_hwnd, (st.playback_status == 2) ? TBPF_PAUSED : TBPF_NORMAL);
    const ULONGLONG cur = static_cast<ULONGLONG>(std::clamp<int64_t>(st.position_us, 0, st.length_us));
    const ULONGLONG tot = static_cast<ULONGLONG>(std::max<int64_t>(1, st.length_us));
    svc->taskbar_list->SetProgressValue(svc->main_hwnd, cur, tot);
}

LRESULT CALLBACK tray_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    auto* svc = reinterpret_cast<xcm_mpris_service_t*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
        svc = static_cast<xcm_mpris_service_t*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(svc));
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    if (!svc) {
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }

    if (svc->msg_taskbar_created != 0 && msg == svc->msg_taskbar_created) {
        // Explorer restarted: re-register system tray icon automatically
        svc->tray_added = false;
        register_or_update_tray_icon(svc, true);
        return 0;
    }

    switch (msg) {
        case WM_XCM_TRAYICON: {
            const UINT ev = LOWORD(lparam);
            if (ev == WM_LBUTTONUP || ev == WM_LBUTTONDBLCLK) {
                push_cmd(svc, XCM_MPRIS_CMD_TOGGLE_WINDOW);
            } else if (ev == WM_MBUTTONUP) {
                push_cmd(svc, XCM_MPRIS_CMD_PLAY_PAUSE);
            } else if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
                show_tray_context_menu(svc);
            }
            return 0;
        }
        case WM_HOTKEY: {
            switch (static_cast<int>(wparam)) {
                case HK_MEDIA_PLAY_PAUSE: push_cmd(svc, XCM_MPRIS_CMD_PLAY_PAUSE); break;
                case HK_MEDIA_STOP:       push_cmd(svc, XCM_MPRIS_CMD_STOP);       break;
                case HK_MEDIA_NEXT:       push_cmd(svc, XCM_MPRIS_CMD_NEXT);       break;
                case HK_MEDIA_PREV:       push_cmd(svc, XCM_MPRIS_CMD_PREV);       break;
                default: break;
            }
            return 0;
        }
        case WM_APPCOMMAND: {
            if (handle_appcommand(svc, lparam)) {
                return TRUE;
            }
            break;
        }
        case WM_XCM_LOOPBACK_TEST: {
            push_cmd(svc, static_cast<xcm_mpris_cmd_type_t>(wparam), static_cast<int64_t>(lparam));
            return 1;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT CALLBACK main_window_subclass_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam,
                                           UINT_PTR /*subclass_id*/, DWORD_PTR ref_data) {
    auto* svc = reinterpret_cast<xcm_mpris_service_t*>(ref_data);
    if (svc) {
        if (svc->msg_taskbar_btn_created != 0 && msg == svc->msg_taskbar_btn_created) {
            svc->thumb_added = false;
            ensure_taskbar_thumb_buttons(svc);
            sync_taskbar_progress(svc);
        } else if (msg == WM_APPCOMMAND) {
            if (handle_appcommand(svc, lparam)) {
                return TRUE;
            }
        } else if (msg == WM_COMMAND && HIWORD(wparam) == THBN_CLICKED) {
            switch (LOWORD(wparam)) {
                case IDTB_PREV:       push_cmd(svc, XCM_MPRIS_CMD_PREV);       return 0;
                case IDTB_PLAY_PAUSE: push_cmd(svc, XCM_MPRIS_CMD_PLAY_PAUSE); return 0;
                case IDTB_NEXT:       push_cmd(svc, XCM_MPRIS_CMD_NEXT);       return 0;
                default: break;
            }
        }
    }
    return DefSubclassProc(hwnd, msg, wparam, lparam);
}

} // namespace

namespace xcm {

void desktop_attach_main_window(xcm_mpris_service_t* svc, SDL_Window* window) {
    if (!svc || !window) return;
    desktop_detach_main_window(svc);

    SDL_PropertiesID props = SDL_GetWindowProperties(window);
    if (props == 0) return;
    HWND hwnd = static_cast<HWND>(SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    if (!hwnd) return;

    svc->main_hwnd = hwnd;
    svc->thumb_added = false;
    SetWindowSubclass(hwnd, &main_window_subclass_proc, 1u, reinterpret_cast<DWORD_PTR>(svc));
    ensure_taskbar_thumb_buttons(svc);
    sync_taskbar_progress(svc);
}

void desktop_detach_main_window(xcm_mpris_service_t* svc) {
    if (!svc) return;
    if (svc->main_hwnd) {
        RemoveWindowSubclass(svc->main_hwnd, &main_window_subclass_proc, 1u);
        svc->main_hwnd = nullptr;
    }
    svc->thumb_added = false;
}

} // namespace xcm

extern "C" {

xcm_mpris_service_t* xcm_mpris_create(void) {
    auto* svc = new xcm_mpris_service{};

    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (SUCCEEDED(hr)) {
        svc->com_initialized = true;
    }

    static const wchar_t* kWndClass = L"XcMusicWin32TrayServiceWnd";
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = &tray_wndproc;
    wc.hInstance     = hinst;
    wc.lpszClassName = kWndClass;
    RegisterClassExW(&wc);

    svc->msg_taskbar_created     = RegisterWindowMessageW(L"TaskbarCreated");
    svc->msg_taskbar_btn_created = RegisterWindowMessageW(L"TaskbarButtonCreated");

    // Top-level invisible popup window (required instead of HWND_MESSAGE so TaskbarCreated
    // broadcasts and TrackPopupMenu foreground dismissal work properly on Windows 7)
    svc->msg_hwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW,
        kWndClass,
        L"xcMusic Tray Host",
        WS_POPUP,
        0, 0, 0, 0,
        nullptr, nullptr, hinst, svc);

    if (!svc->msg_hwnd) {
        xcm_mpris_destroy(svc);
        return nullptr;
    }

    svc->tray_icon      = load_app_tray_icon();
    svc->cached_tooltip = L"xcMusic";
    register_or_update_tray_icon(svc, true);

    // Best-effort global media hotkey registration (non-fatal if another app holds them)
    bool hk = false;
    hk |= (RegisterHotKey(svc->msg_hwnd, HK_MEDIA_PLAY_PAUSE, 0, VK_MEDIA_PLAY_PAUSE) != FALSE);
    hk |= (RegisterHotKey(svc->msg_hwnd, HK_MEDIA_STOP,       0, VK_MEDIA_STOP)       != FALSE);
    hk |= (RegisterHotKey(svc->msg_hwnd, HK_MEDIA_NEXT,       0, VK_MEDIA_NEXT_TRACK) != FALSE);
    hk |= (RegisterHotKey(svc->msg_hwnd, HK_MEDIA_PREV,       0, VK_MEDIA_PREV_TRACK) != FALSE);
    svc->hotkeys_active = hk;

    return svc;
}

void xcm_mpris_destroy(xcm_mpris_service_t* svc) {
    if (!svc) return;

    xcm::desktop_detach_main_window(svc);

    if (svc->msg_hwnd) {
        UnregisterHotKey(svc->msg_hwnd, HK_MEDIA_PLAY_PAUSE);
        UnregisterHotKey(svc->msg_hwnd, HK_MEDIA_STOP);
        UnregisterHotKey(svc->msg_hwnd, HK_MEDIA_NEXT);
        UnregisterHotKey(svc->msg_hwnd, HK_MEDIA_PREV);

        if (svc->tray_added) {
            NOTIFYICONDATAW nid{};
            nid.cbSize = sizeof(nid);
            nid.hWnd   = svc->msg_hwnd;
            nid.uID    = kTrayIconUid;
            Shell_NotifyIconW(NIM_DELETE, &nid);
            svc->tray_added = false;
        }
        DestroyWindow(svc->msg_hwnd);
        svc->msg_hwnd = nullptr;
    }

    if (svc->taskbar_list) {
        svc->taskbar_list->Release();
        svc->taskbar_list = nullptr;
    }
    if (svc->tray_icon) {
        DestroyIcon(svc->tray_icon);
        svc->tray_icon = nullptr;
    }
    for (HICON& ic : svc->thumb_icons) {
        if (ic) {
            DestroyIcon(ic);
            ic = nullptr;
        }
    }
    if (svc->com_initialized) {
        CoUninitialize();
        svc->com_initialized = false;
    }

    delete svc;
}

void xcm_mpris_poll(xcm_mpris_service_t* svc) {
    if (!svc || !svc->msg_hwnd) return;
    MSG msg{};
    while (PeekMessageW(&msg, svc->msg_hwnd, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

bool xcm_mpris_pop_command(xcm_mpris_service_t* svc, xcm_mpris_command_t* out_cmd) {
    if (!svc || !out_cmd || svc->q_count == 0) return false;
    *out_cmd    = svc->queue[svc->q_head];
    svc->q_head = (svc->q_head + 1u) % kMaxCmdQueue;
    svc->q_count--;
    return true;
}

void xcm_mpris_update_state(xcm_mpris_service_t* svc, const xcm_mpris_state_t* state) {
    if (!svc || !state) return;

    const bool meta_changed =
        !svc->state_initialized ||
        svc->last_state.playback_status != state->playback_status ||
        svc->last_state.autodj_enabled  != state->autodj_enabled ||
        std::strcmp(svc->last_state.title,  state->title)  != 0 ||
        std::strcmp(svc->last_state.artist, state->artist) != 0;

    const bool pos_bucket_changed =
        !svc->state_initialized ||
        (svc->last_state.position_us / 500000LL) != (state->position_us / 500000LL) ||
        svc->last_state.length_us != state->length_us ||
        svc->last_state.playback_status != state->playback_status;

    svc->last_state        = *state;
    svc->state_initialized = true;

    if (meta_changed) {
        svc->cached_tooltip = build_tray_tooltip(*state);
        register_or_update_tray_icon(svc, false);
    }
    if (pos_bucket_changed && svc->main_hwnd) {
        ensure_taskbar_thumb_buttons(svc);
        sync_taskbar_progress(svc);
    }
}

void xcm_mpris_emit_seeked(xcm_mpris_service_t* svc, int64_t position_us) {
    if (!svc) return;
    svc->last_state.position_us = position_us;
    if (svc->main_hwnd) {
        sync_taskbar_progress(svc);
    }
}

bool xcm_mpris_is_connected(const xcm_mpris_service_t* svc) {
    return svc && svc->msg_hwnd != nullptr;
}

bool xcm_mpris_is_tray_registered(const xcm_mpris_service_t* svc) {
    return svc && svc->tray_added;
}

bool xcm_mpris_verify_loopback(xcm_mpris_service_t* svc) {
    if (!svc || !svc->msg_hwnd) return false;

    // Drain any prior queued events
    xcm_mpris_poll(svc);
    xcm_mpris_command_t tmp{};
    while (xcm_mpris_pop_command(svc, &tmp)) {}

    // 1. Verify WM_APPCOMMAND media key dispatch through Win32 WndProc
    LPARAM appcmd_lp = static_cast<LPARAM>(APPCOMMAND_MEDIA_PLAY_PAUSE) << 16;
    SendMessageW(svc->msg_hwnd, WM_APPCOMMAND, reinterpret_cast<WPARAM>(svc->msg_hwnd), appcmd_lp);

    // 2. Verify queued PostMessageW tray/loopback command delivery via xcm_mpris_poll
    PostMessageW(svc->msg_hwnd, WM_XCM_LOOPBACK_TEST,
                 static_cast<WPARAM>(XCM_MPRIS_CMD_TOGGLE_AUTODJ), 0);
    PostMessageW(svc->msg_hwnd, WM_XCM_TRAYICON, kTrayIconUid, WM_LBUTTONUP);
    xcm_mpris_poll(svc);

    xcm_mpris_command_t c1{}, c2{}, c3{};
    const bool ok =
        xcm_mpris_pop_command(svc, &c1) && c1.type == XCM_MPRIS_CMD_PLAY_PAUSE &&
        xcm_mpris_pop_command(svc, &c2) && c2.type == XCM_MPRIS_CMD_TOGGLE_AUTODJ &&
        xcm_mpris_pop_command(svc, &c3) && c3.type == XCM_MPRIS_CMD_TOGGLE_WINDOW;

    while (xcm_mpris_pop_command(svc, &tmp)) {}
    return ok;
}

bool xcm_mpris_show_item_in_file_manager(xcm_mpris_service_t* /*svc*/, const char* filepath) {
    if (!filepath || filepath[0] == '\0') return false;
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p = xcm::fs_from_utf8(filepath);
    fs::path canon = fs::weakly_canonical(p, ec);
    const std::wstring wpath = (ec ? p : canon).wstring();
    if (wpath.empty()) return false;

    PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(wpath.c_str());
    if (pidl) {
        HRESULT hr = SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
        ILFree(pidl);
        if (SUCCEEDED(hr)) {
            return true;
        }
    }

    std::wstring args = L"/select,\"" + wpath + L"\"";
    HINSTANCE res = ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(res) > 32;
}

} // extern "C"

#endif // _WIN32
