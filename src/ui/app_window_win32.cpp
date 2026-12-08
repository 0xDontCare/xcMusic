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

#include "ui/app_window.hpp"
#include "audio/audio_engine.hpp"
#include "core/app_paths.hpp"
#include "core/version.hpp"
#include "platform/platform_desktop.hpp"
#include "platform/platform_fs.hpp"

#include <windows.h>
#include <windowsx.h>
#include <commdlg.h>
#include <d3d9.h>
#include <d3d11.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <thread>
#include <unordered_map>
#include <vector>

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_dx9.h>
#include <imgui_impl_win32.h>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace xcm {

namespace {

constexpr wchar_t kWin32MainWndClass[] = L"XcMusicWin32MainWindowClass";
constexpr int     kAppIconResourceId   = 101; // Matches IDI_ICON1 in packaging/win7/xcmusic.rc

enum class WinRendererKind : uint8_t {
    None     = 0,
    D3D9Hal  = 1,
    D3D11    = 2
};

struct Dx11TextureEntry {
    ID3D11Texture2D*          texture = nullptr;
    ID3D11ShaderResourceView* srv     = nullptr;
    int                       width   = 0;
    int                       height  = 0;
};

} // namespace

struct AppWindow::PlatformBackend {
    HWND                hwnd                = nullptr;
    HICON               icon_big            = nullptr;
    HICON               icon_small          = nullptr;
    WinRendererKind     renderer            = WinRendererKind::None;

    // Direct3D 9 Hardware Backend (primary on all 2006-2012+ Windows 7 GPUs)
    IDirect3D9*         d3d9                = nullptr;
    IDirect3DDevice9*   d3d9_dev            = nullptr;
    D3DPRESENT_PARAMETERS d3d9_pp{};
    bool                d3d9_device_lost    = false;

    // Direct3D 11 Hardware / WARP Fallback (runtime-loaded for driverless VMs / Standard VGA)
    HMODULE             d3d11_dll           = nullptr;
    IDXGISwapChain*     dx11_swapchain      = nullptr;
    ID3D11Device*       dx11_dev            = nullptr;
    ID3D11DeviceContext* dx11_ctx           = nullptr;
    ID3D11RenderTargetView* dx11_rtv        = nullptr;
    std::unordered_map<uint64_t, Dx11TextureEntry> dx11_textures;

    UINT                pending_resize_w    = 0;
    UINT                pending_resize_h    = 0;
    int                 active_hold_frames  = 15;
    LARGE_INTEGER       qpc_freq{};
    AppWindow*          owner               = nullptr;

    void create_dx11_rtv() {
        if (!dx11_swapchain || !dx11_dev) return;
        ID3D11Texture2D* back_buf = nullptr;
        if (SUCCEEDED(dx11_swapchain->GetBuffer(0, IID_PPV_ARGS(&back_buf))) && back_buf) {
            dx11_dev->CreateRenderTargetView(back_buf, nullptr, &dx11_rtv);
            back_buf->Release();
        }
    }

    void cleanup_dx11_rtv() {
        if (dx11_rtv) {
            dx11_rtv->Release();
            dx11_rtv = nullptr;
        }
    }

    void reset_d3d9_device() {
        if (!d3d9_dev) return;
        ImGui_ImplDX9_InvalidateDeviceObjects();
        HRESULT hr = d3d9_dev->Reset(&d3d9_pp);
        if (hr == D3DERR_INVALIDCALL) {
            d3d9_device_lost = true;
            return;
        }
        d3d9_device_lost = FAILED(hr);
        if (!d3d9_device_lost) {
            ImGui_ImplDX9_CreateDeviceObjects();
        }
    }
};

namespace {

void run_win32_open_files_thread(std::string init_dir_utf8,
                                 bool allow_multi,
                                 std::mutex* mtx,
                                 std::vector<std::string>* out_multi,
                                 std::string* out_single) {
    std::thread([=]() {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

        const size_t buf_chars = allow_multi ? 65536u : 4096u;
        std::vector<wchar_t> file_buf(buf_chars, L'\0');
        std::wstring winit = utf8_to_wide(init_dir_utf8);
        std::replace(winit.begin(), winit.end(), L'/', L'\\');

        static constexpr wchar_t kFilter[] =
            L"Audio Files\0*.flac;*.mp3;*.ogg;*.opus;*.wav;*.m4a;*.aac;*.wv;*.aiff;*.aif;*.mp4;*.oga\0"
            L"All Files (*.*)\0*.*\0\0";

        OPENFILENAMEW ofn{};
        ofn.lStructSize     = sizeof(ofn);
        ofn.hwndOwner       = nullptr;
        ofn.lpstrFilter     = kFilter;
        ofn.nFilterIndex    = 1;
        ofn.lpstrFile       = file_buf.data();
        ofn.nMaxFile        = static_cast<DWORD>(file_buf.size());
        ofn.lpstrInitialDir = winit.empty() ? nullptr : winit.c_str();
        ofn.Flags           = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (allow_multi) {
            ofn.Flags |= OFN_ALLOWMULTISELECT;
        }

        if (GetOpenFileNameW(&ofn)) {
            const wchar_t* p = file_buf.data();
            std::wstring first_part(p);
            p += first_part.size() + 1;

            if (!allow_multi || *p == L'\0') {
                const std::string chosen = wide_to_utf8(first_part);
                if (!chosen.empty() && mtx) {
                    std::lock_guard<std::mutex> lock(*mtx);
                    if (out_single) *out_single = chosen;
                    if (out_multi)  out_multi->push_back(chosen);
                }
            } else {
                std::vector<std::string> results;
                std::filesystem::path dir_path(first_part);
                while (*p != L'\0') {
                    std::wstring fname(p);
                    p += fname.size() + 1;
                    results.push_back(fs_to_utf8(dir_path / fname));
                }
                if (!results.empty() && mtx && out_multi) {
                    std::lock_guard<std::mutex> lock(*mtx);
                    for (auto& s : results) {
                        out_multi->push_back(std::move(s));
                    }
                }
            }
        }

        CoUninitialize();
    }).detach();
}

void run_win32_open_folder_thread(std::string init_dir_utf8,
                                  std::mutex* mtx,
                                  std::vector<std::string>* out_dirs) {
    std::thread([=]() {
        HRESULT hr_co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        bool picked_any = false;

        IFileOpenDialog* dlg = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(&dlg))) && dlg) {
            DWORD opts = 0;
            if (SUCCEEDED(dlg->GetOptions(&opts))) {
                dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM |
                                FOS_PATHMUSTEXIST | FOS_ALLOWMULTISELECT);
            }
            if (!init_dir_utf8.empty()) {
                std::wstring wdir = utf8_to_wide(init_dir_utf8);
                std::replace(wdir.begin(), wdir.end(), L'/', L'\\');
                IShellItem* folder_item = nullptr;
                if (SUCCEEDED(SHCreateItemFromParsingName(wdir.c_str(), nullptr,
                                                          IID_PPV_ARGS(&folder_item))) && folder_item) {
                    dlg->SetFolder(folder_item);
                    folder_item->Release();
                }
            }
            if (SUCCEEDED(dlg->Show(nullptr))) {
                IShellItemArray* items = nullptr;
                if (SUCCEEDED(dlg->GetResults(&items)) && items) {
                    DWORD count = 0;
                    items->GetCount(&count);
                    std::vector<std::string> dirs;
                    for (DWORD i = 0; i < count; ++i) {
                        IShellItem* item = nullptr;
                        if (SUCCEEDED(items->GetItemAt(i, &item)) && item) {
                            PWSTR psz = nullptr;
                            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &psz)) && psz) {
                                dirs.push_back(wide_to_utf8(psz));
                                CoTaskMemFree(psz);
                            }
                            item->Release();
                        }
                    }
                    items->Release();
                    if (!dirs.empty() && mtx && out_dirs) {
                        std::lock_guard<std::mutex> lock(*mtx);
                        for (auto& d : dirs) out_dirs->push_back(std::move(d));
                        picked_any = true;
                    }
                }
            }
            dlg->Release();
        } else {
            // Classic SHBrowseForFolderW safety fallback
            wchar_t disp_name[MAX_PATH] = {0};
            BROWSEINFOW bi{};
            bi.pszDisplayName = disp_name;
            bi.lpszTitle      = L"Select Music Folder";
            bi.ulFlags        = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_USENEWUI;
            PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
            if (pidl) {
                wchar_t path_buf[MAX_PATH] = {0};
                if (SHGetPathFromIDListW(pidl, path_buf) && path_buf[0] != L'\0') {
                    if (mtx && out_dirs) {
                        std::lock_guard<std::mutex> lock(*mtx);
                        out_dirs->push_back(wide_to_utf8(path_buf));
                        picked_any = true;
                    }
                }
                CoTaskMemFree(pidl);
            }
        }

        (void)picked_any;
        if (SUCCEEDED(hr_co)) {
            CoUninitialize();
        }
    }).detach();
}

} // namespace

void AppWindow::open_add_files_dialog() {
    run_win32_open_files_thread(state_.browser_current_dir, true,
                                &pending_dialog_mutex_, &pending_add_files_, nullptr);
}

void AppWindow::open_add_folder_dialog() {
    run_win32_open_folder_thread(state_.browser_current_dir,
                                 &pending_dialog_mutex_, &pending_add_dirs_);
}

void AppWindow::open_change_path_browse_dialog() {
    std::string init_dir = state_.browser_current_dir;
    if (state_.change_path_modal.new_path[0] != '\0') {
        std::error_code ec;
        std::filesystem::path p = fs_from_utf8(state_.change_path_modal.new_path);
        if (p.has_parent_path() && std::filesystem::is_directory(p.parent_path(), ec)) {
            init_dir = fs_to_utf8(p.parent_path());
        }
    }
    run_win32_open_files_thread(init_dir, false,
                                &pending_dialog_mutex_, nullptr, &pending_change_path_file_);
}

void AppWindow::minimize_window() {
    if (backend_ && backend_->hwnd) {
        ShowWindow(backend_->hwnd, SW_MINIMIZE);
    }
}

void AppWindow::toggle_maximize_window() {
    if (!backend_ || !backend_->hwnd) return;
    if (IsZoomed(backend_->hwnd)) {
        ShowWindow(backend_->hwnd, SW_RESTORE);
    } else {
        ShowWindow(backend_->hwnd, SW_MAXIMIZE);
    }
}

bool AppWindow::is_window_maximized() const noexcept {
    if (!backend_ || !backend_->hwnd) return false;
    return IsZoomed(backend_->hwnd) != FALSE;
}

void AppWindow::backend_set_window_visible(bool visible) {
    if (!backend_ || !backend_->hwnd) return;
    if (visible) {
        ShowWindow(backend_->hwnd, IsIconic(backend_->hwnd) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(backend_->hwnd);
        backend_->active_hold_frames = 15;
    } else {
        ShowWindow(backend_->hwnd, SW_HIDE);
    }
}

float AppWindow::backend_display_dpi_scale() const noexcept {
    if (backend_ && backend_->hwnd) {
        float s = ImGui_ImplWin32_GetDpiScaleForHwnd(backend_->hwnd);
        if (s > 0.1f) return s;
    }
    HDC screen_dc = GetDC(nullptr);
    if (screen_dc) {
        int dpi = GetDeviceCaps(screen_dc, LOGPIXELSX);
        ReleaseDC(nullptr, screen_dc);
        if (dpi > 0) {
            return static_cast<float>(dpi) / 96.0f;
        }
    }
    return 1.0f;
}

ImTextureID AppWindow::backend_upload_rgba_texture(ImTextureID existing,
                                                   int w,
                                                   int h,
                                                   const uint8_t* rgba_pixels,
                                                   bool dynamic_update) {
    if (!backend_ || !rgba_pixels || w <= 0 || h <= 0) {
        return existing;
    }

    if (backend_->renderer == WinRendererKind::D3D9Hal && backend_->d3d9_dev) {
        IDirect3DTexture9* tex = (existing != ImTextureID_Invalid)
                                     ? reinterpret_cast<IDirect3DTexture9*>(static_cast<uintptr_t>(existing))
                                     : nullptr;
        if (tex && !dynamic_update) {
            D3DSURFACE_DESC desc{};
            if (FAILED(tex->GetLevelDesc(0, &desc)) ||
                static_cast<int>(desc.Width) != w || static_cast<int>(desc.Height) != h) {
                tex->Release();
                tex = nullptr;
            }
        }
        if (!tex) {
            if (FAILED(backend_->d3d9_dev->CreateTexture(
                    static_cast<UINT>(w), static_cast<UINT>(h), 1, 0,
                    D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex, nullptr)) || !tex) {
                return ImTextureID_Invalid;
            }
        }
        D3DLOCKED_RECT lr{};
        if (SUCCEEDED(tex->LockRect(0, &lr, nullptr, 0)) && lr.pBits) {
            for (int y = 0; y < h; ++y) {
                const uint8_t* src_row = rgba_pixels + static_cast<size_t>(y) * static_cast<size_t>(w) * 4u;
                uint8_t* dst_row       = static_cast<uint8_t*>(lr.pBits) + static_cast<size_t>(y) * static_cast<size_t>(lr.Pitch);
                for (int x = 0; x < w; ++x) {
                    dst_row[x * 4 + 0] = src_row[x * 4 + 2]; // B
                    dst_row[x * 4 + 1] = src_row[x * 4 + 1]; // G
                    dst_row[x * 4 + 2] = src_row[x * 4 + 0]; // R
                    dst_row[x * 4 + 3] = src_row[x * 4 + 3]; // A
                }
            }
            tex->UnlockRect(0);
        }
        return static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(tex));
    }

    if (backend_->renderer == WinRendererKind::D3D11 && backend_->dx11_dev && backend_->dx11_ctx) {
        if (existing != ImTextureID_Invalid) {
            auto it = backend_->dx11_textures.find(static_cast<uint64_t>(existing));
            if (it != backend_->dx11_textures.end()) {
                if (dynamic_update && it->second.width == w && it->second.height == h && it->second.texture) {
                    backend_->dx11_ctx->UpdateSubresource(
                        it->second.texture, 0, nullptr, rgba_pixels, static_cast<UINT>(w * 4), 0);
                    return existing;
                }
                ImTextureID old = existing;
                backend_destroy_texture(old);
            }
        }

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width            = static_cast<UINT>(w);
        desc.Height           = static_cast<UINT>(h);
        desc.MipLevels        = 1;
        desc.ArraySize        = 1;
        desc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage            = D3D11_USAGE_DEFAULT;
        desc.BindFlags        = D3D11_BIND_SHADER_RESOURCE;

        D3D11_SUBRESOURCE_DATA init_data{};
        init_data.pSysMem          = rgba_pixels;
        init_data.SysMemPitch      = static_cast<UINT>(w * 4);
        init_data.SysMemSlicePitch = 0;

        ID3D11Texture2D* tex2d = nullptr;
        if (FAILED(backend_->dx11_dev->CreateTexture2D(&desc, &init_data, &tex2d)) || !tex2d) {
            return ImTextureID_Invalid;
        }

        D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc{};
        srv_desc.Format                    = DXGI_FORMAT_R8G8B8A8_UNORM;
        srv_desc.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
        srv_desc.Texture2D.MipLevels       = 1;
        srv_desc.Texture2D.MostDetailedMip = 0;

        ID3D11ShaderResourceView* srv = nullptr;
        if (FAILED(backend_->dx11_dev->CreateShaderResourceView(tex2d, &srv_desc, &srv)) || !srv) {
            tex2d->Release();
            return ImTextureID_Invalid;
        }

        const uint64_t key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(srv));
        backend_->dx11_textures[key] = Dx11TextureEntry{tex2d, srv, w, h};
        return static_cast<ImTextureID>(key);
    }

    return ImTextureID_Invalid;
}

void AppWindow::backend_destroy_texture(ImTextureID& tex) {
    if (tex == ImTextureID_Invalid || !backend_) {
        tex = ImTextureID_Invalid;
        return;
    }

    if (backend_->renderer == WinRendererKind::D3D9Hal) {
        auto* d9_tex = reinterpret_cast<IDirect3DTexture9*>(static_cast<uintptr_t>(tex));
        if (d9_tex) {
            d9_tex->Release();
        }
    } else if (backend_->renderer == WinRendererKind::D3D11) {
        auto it = backend_->dx11_textures.find(static_cast<uint64_t>(tex));
        if (it != backend_->dx11_textures.end()) {
            if (it->second.srv)     it->second.srv->Release();
            if (it->second.texture) it->second.texture->Release();
            backend_->dx11_textures.erase(it);
        }
    }
    tex = ImTextureID_Invalid;
}

namespace {

LRESULT CALLBACK win32_main_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    auto* backend = reinterpret_cast<AppWindow::PlatformBackend*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
        backend = static_cast<AppWindow::PlatformBackend*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(backend));
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }

    if (backend) {
        switch (msg) {
            case WM_MOUSEMOVE:
            case WM_LBUTTONDOWN:
            case WM_LBUTTONUP:
            case WM_RBUTTONDOWN:
            case WM_RBUTTONUP:
            case WM_MBUTTONDOWN:
            case WM_MBUTTONUP:
            case WM_MOUSEWHEEL:
            case WM_MOUSEHWHEEL:
            case WM_KEYDOWN:
            case WM_KEYUP:
            case WM_SYSKEYDOWN:
            case WM_SYSKEYUP:
            case WM_CHAR:
                backend->active_hold_frames = 15;
                break;
            default:
                break;
        }
    }

    if (ImGui::GetCurrentContext() && ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam)) {
        return TRUE;
    }

    switch (msg) {
        case WM_NCCALCSIZE: {
            // Borderless custom client frame while preserving Win7 Aero Snap, taskbar animations & shadow
            if (wparam == TRUE && IsZoomed(hwnd)) {
                auto* nccs = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
                HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                if (mon && GetMonitorInfoW(mon, &mi)) {
                    nccs->rgrc[0] = mi.rcWork;
                }
            }
            return 0;
        }
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lparam);
            mmi->ptMinTrackSize.x = 900;
            mmi->ptMinTrackSize.y = 580;
            HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (mon && GetMonitorInfoW(mon, &mi)) {
                mmi->ptMaxPosition.x = std::abs(mi.rcWork.left - mi.rcMonitor.left);
                mmi->ptMaxPosition.y = std::abs(mi.rcWork.top  - mi.rcMonitor.top);
                mmi->ptMaxSize.x     = mi.rcWork.right  - mi.rcWork.left;
                mmi->ptMaxSize.y     = mi.rcWork.bottom - mi.rcWork.top;
            }
            return 0;
        }
        case WM_SIZE: {
            if (backend && wparam != SIZE_MINIMIZED) {
                backend->pending_resize_w   = static_cast<UINT>(LOWORD(lparam));
                backend->pending_resize_h   = static_cast<UINT>(HIWORD(lparam));
                backend->active_hold_frames = 15;
            }
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_DROPFILES: {
            HDROP hdrop = reinterpret_cast<HDROP>(wparam);
            if (backend && backend->owner && hdrop) {
                const UINT cnt = DragQueryFileW(hdrop, 0xFFFFFFFFu, nullptr, 0);
                for (UINT i = 0; i < cnt; ++i) {
                    const UINT need = DragQueryFileW(hdrop, i, nullptr, 0);
                    if (need > 0) {
                        std::wstring wpath(static_cast<size_t>(need) + 1u, L'\0');
                        DragQueryFileW(hdrop, i, wpath.data(), need + 1u);
                        wpath.resize(need);
                        std::error_code ec;
                        if (std::filesystem::is_directory(std::filesystem::path(wpath), ec)) {
                            backend->owner->state().add_directory_to_queue(wide_to_utf8(wpath));
                        } else {
                            backend->owner->state().enqueue_external_file(wide_to_utf8(wpath), i == 0);
                        }
                    }
                }
                DragFinish(hdrop);
                backend->active_hold_frames = 15;
            }
            return 0;
        }
        case WM_CLOSE: {
            if (backend && backend->owner) {
                backend->owner->request_window_close_or_tray();
                return 0;
            }
            break;
        }
        case WM_DESTROY:
            return 0;
        default:
            break;
    }

    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

} // namespace

bool AppWindow::backend_init(const char* title, int width, int height) {
    ImGui_ImplWin32_EnableDpiAwareness();

    backend_        = new PlatformBackend{};
    backend_->owner = this;
    QueryPerformanceFrequency(&backend_->qpc_freq);

    HINSTANCE hinst = GetModuleHandleW(nullptr);
    backend_->icon_big = static_cast<HICON>(LoadImageW(
        hinst, MAKEINTRESOURCEW(kAppIconResourceId), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
    backend_->icon_small = static_cast<HICON>(LoadImageW(
        hinst, MAKEINTRESOURCEW(kAppIconResourceId), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));

    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_DBLCLKS;
    wc.lpfnWndProc   = [](HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) -> LRESULT {
        if (msg == WM_NCHITTEST) {
            auto* b = reinterpret_cast<AppWindow::PlatformBackend*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            if (b && b->owner) {
                POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
                RECT rc{};
                if (GetClientRect(hwnd, &rc)) {
                    ScreenToClient(hwnd, &pt);
                    const int w = rc.right - rc.left;
                    const int h = rc.bottom - rc.top;
                    if (!IsZoomed(hwnd)) {
                        constexpr int kBorder = 5;
                        const bool left   = pt.x < kBorder;
                        const bool right  = pt.x >= (w - kBorder);
                        const bool top    = pt.y < kBorder;
                        const bool bottom = pt.y >= (h - kBorder);
                        if (top && left)     return HTTOPLEFT;
                        if (top && right)    return HTTOPRIGHT;
                        if (bottom && left)  return HTBOTTOMLEFT;
                        if (bottom && right) return HTBOTTOMRIGHT;
                        if (top)             return HTTOP;
                        if (bottom)          return HTBOTTOM;
                        if (left)            return HTLEFT;
                        if (right)           return HTRIGHT;
                    }
                    const AppWindow* self = b->owner;
                    if (!self->any_popup_open_) {
                        const float s     = std::clamp(self->state_.ui_scale, 0.70f, 2.5f);
                        const int tb_h    = static_cast<int>(std::round(26.0f * s));
                        const int drag_x0 = static_cast<int>(std::ceil(self->titlebar_drag_min_x_));
                        const int drag_x1 = static_cast<int>(std::floor(self->titlebar_drag_max_x_));
                        if (pt.y >= 0 && pt.y < tb_h && drag_x1 > drag_x0 &&
                            pt.x > drag_x0 && pt.x < drag_x1) {
                            return HTCAPTION;
                        }
                    }
                    return HTCLIENT;
                }
            }
        }
        return win32_main_wndproc(hwnd, msg, wparam, lparam);
    };
    wc.hInstance     = hinst;
    wc.hIcon         = backend_->icon_big;
    wc.hIconSm       = backend_->icon_small;
    wc.hCursor       = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // IDC_ARROW
    wc.lpszClassName = kWin32MainWndClass;
    RegisterClassExW(&wc);

    // Clamp initial window size & center inside usable desktop work area (supports 1024x768 XGA+)
    RECT work_rc{0, 0, 1360, 820};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work_rc, 0);
    const int work_w = std::max(800, static_cast<int>(work_rc.right - work_rc.left));
    const int work_h = std::max(560, static_cast<int>(work_rc.bottom - work_rc.top));
    const int init_w = std::min(width,  std::max(900, work_w - 16));
    const int init_h = std::min(height, std::max(580, work_h - 16));
    const int pos_x  = work_rc.left + std::max(0, (work_w - init_w) / 2);
    const int pos_y  = work_rc.top  + std::max(0, (work_h - init_h) / 2);

    const std::wstring wtitle = utf8_to_wide(title ? title : "xcMusic");
    const DWORD style = WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU | WS_CLIPCHILDREN;

    backend_->hwnd = CreateWindowExW(
        WS_EX_APPWINDOW,
        kWin32MainWndClass,
        wtitle.c_str(),
        style,
        pos_x, pos_y, init_w, init_h,
        nullptr, nullptr, hinst, backend_);

    if (!backend_->hwnd) {
        std::fprintf(stderr, "[AppWindow] CreateWindowExW failed (err=%lu).\n",
                     static_cast<unsigned long>(GetLastError()));
        backend_shutdown();
        return false;
    }

    // Force initial WM_NCCALCSIZE so client rect equals exact window rect
    SetWindowPos(backend_->hwnd, nullptr, pos_x, pos_y, init_w, init_h,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    DragAcceptFiles(backend_->hwnd, TRUE);

    const char* force_warp_env = std::getenv("XCMUSIC_FORCE_WARP");
    const bool  force_warp     = (force_warp_env && force_warp_env[0] == '1');

    // 1. Primary Renderer: Native Hardware Direct3D 9 (d3d9.dll — universal across all 2006-2012+ Win7 GPUs)
    if (!force_warp) {
        backend_->d3d9 = Direct3DCreate9(D3D_SDK_VERSION);
        if (backend_->d3d9) {
            D3DPRESENT_PARAMETERS pp{};
            pp.Windowed               = TRUE;
            pp.SwapEffect             = D3DSWAPEFFECT_DISCARD;
            pp.BackBufferFormat       = D3DFMT_A8R8G8B8;
            pp.BackBufferWidth        = static_cast<UINT>(init_w);
            pp.BackBufferHeight       = static_cast<UINT>(init_h);
            pp.EnableAutoDepthStencil = FALSE;
            pp.PresentationInterval   = D3DPRESENT_INTERVAL_ONE;
            pp.hDeviceWindow          = backend_->hwnd;

            HRESULT hr = backend_->d3d9->CreateDevice(
                D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, backend_->hwnd,
                D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE,
                &pp, &backend_->d3d9_dev);
            if (FAILED(hr)) {
                hr = backend_->d3d9->CreateDevice(
                    D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, backend_->hwnd,
                    D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE,
                    &pp, &backend_->d3d9_dev);
            }
            if (SUCCEEDED(hr) && backend_->d3d9_dev) {
                backend_->d3d9_pp  = pp;
                backend_->renderer = WinRendererKind::D3D9Hal;
                D3DADAPTER_IDENTIFIER9 ident{};
                if (SUCCEEDED(backend_->d3d9->GetAdapterIdentifier(D3DADAPTER_DEFAULT, 0, &ident))) {
                    std::fprintf(stderr, "[AppWindow] Native Win32 + Direct3D 9 HAL active (%s)\n", ident.Description);
                } else {
                    std::fprintf(stderr, "[AppWindow] Native Win32 + Direct3D 9 HAL active\n");
                }
            } else {
                backend_->d3d9->Release();
                backend_->d3d9 = nullptr;
            }
        }
    }

    // 2. Automatic Fallback: Built-in Windows 7 SP1 Direct3D 11 / WARP (for driverless Standard VGA / VMs)
    if (backend_->renderer == WinRendererKind::None) {
        backend_->d3d11_dll = LoadLibraryW(L"d3d11.dll");
        if (backend_->d3d11_dll) {
            auto fn_create = reinterpret_cast<PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN>(
                reinterpret_cast<void*>(GetProcAddress(backend_->d3d11_dll, "D3D11CreateDeviceAndSwapChain")));
            if (fn_create) {
                DXGI_SWAP_CHAIN_DESC sd{};
                sd.BufferCount                        = 2;
                sd.BufferDesc.Width                   = static_cast<UINT>(init_w);
                sd.BufferDesc.Height                  = static_cast<UINT>(init_h);
                sd.BufferDesc.Format                  = DXGI_FORMAT_R8G8B8A8_UNORM;
                sd.BufferDesc.RefreshRate.Numerator   = 60;
                sd.BufferDesc.RefreshRate.Denominator = 1;
                sd.Flags                              = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
                sd.BufferUsage                        = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                sd.OutputWindow                       = backend_->hwnd;
                sd.SampleDesc.Count                   = 1;
                sd.Windowed                           = TRUE;
                sd.SwapEffect                         = DXGI_SWAP_EFFECT_DISCARD;

                static constexpr D3D_FEATURE_LEVEL kLevels[6] = {
                    D3D_FEATURE_LEVEL_11_0,
                    D3D_FEATURE_LEVEL_10_1,
                    D3D_FEATURE_LEVEL_10_0,
                    D3D_FEATURE_LEVEL_9_3,
                    D3D_FEATURE_LEVEL_9_2,
                    D3D_FEATURE_LEVEL_9_1
                };
                D3D_FEATURE_LEVEL achieved{};
                HRESULT hr = E_FAIL;
                if (!force_warp) {
                    hr = fn_create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                   kLevels, 6, D3D11_SDK_VERSION, &sd,
                                   &backend_->dx11_swapchain, &backend_->dx11_dev, &achieved, &backend_->dx11_ctx);
                }
                const bool used_warp = FAILED(hr);
                if (used_warp) {
                    hr = fn_create(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                                   kLevels, 6, D3D11_SDK_VERSION, &sd,
                                   &backend_->dx11_swapchain, &backend_->dx11_dev, &achieved, &backend_->dx11_ctx);
                }
                if (SUCCEEDED(hr) && backend_->dx11_swapchain && backend_->dx11_dev && backend_->dx11_ctx) {
                    backend_->create_dx11_rtv();
                    backend_->renderer = WinRendererKind::D3D11;
                    std::fprintf(stderr, "[AppWindow] Native Win32 + Direct3D 11 %s active (Feature Level %u.%u)\n",
                                 used_warp ? "WARP" : "Hardware",
                                 static_cast<unsigned>((achieved >> 12) & 0xFu),
                                 static_cast<unsigned>((achieved >> 8)  & 0xFu));
                }
            }
        }
    }

    if (backend_->renderer == WinRendererKind::None) {
        std::fprintf(stderr, "[AppWindow] Failed to initialize Direct3D 9 HAL or Direct3D 11 WARP.\n");
        backend_shutdown();
        return false;
    }

    ShowWindow(backend_->hwnd, SW_SHOWDEFAULT);
    UpdateWindow(backend_->hwnd);
    desktop_attach_main_window(mpris_, backend_->hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;

    configure_multilingual_fonts(13.0f);
    apply_imgui_theme(state_.active_theme_key, state_.theme_id, 1.0f,
                      state_.aero_tint_preset, state_.aero_glass_opacity);

    ImGui_ImplWin32_Init(backend_->hwnd);
    bool renderer_ok = false;
    if (backend_->renderer == WinRendererKind::D3D9Hal) {
        renderer_ok = ImGui_ImplDX9_Init(backend_->d3d9_dev);
    } else if (backend_->renderer == WinRendererKind::D3D11) {
        renderer_ok = ImGui_ImplDX11_Init(backend_->dx11_dev, backend_->dx11_ctx);
    }
    if (!renderer_ok) {
        std::fprintf(stderr, "[AppWindow] Dear ImGui Direct3D renderer initialization failed.\n");
        backend_shutdown();
        return false;
    }

    wayland_blur_.init(backend_->hwnd);

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    last_ticks_ = static_cast<uint64_t>(now.QuadPart);
    return true;
}

int AppWindow::backend_run_loop() {
    while (running_) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                running_ = false;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!running_) break;

        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        const uint64_t now_qpc = static_cast<uint64_t>(now.QuadPart);
        double dt_sec = (backend_ && backend_->qpc_freq.QuadPart > 0)
                            ? (static_cast<double>(now_qpc - last_ticks_) /
                               static_cast<double>(backend_->qpc_freq.QuadPart))
                            : (1.0 / 60.0);
        last_ticks_ = now_qpc;
        if (dt_sec <= 0.0 || dt_sec > 0.25) {
            dt_sec = 1.0 / 60.0;
        }

        const bool is_minimized = (backend_ && backend_->hwnd) ? (IsIconic(backend_->hwnd) != FALSE) : false;
        const bool ui_visible   = !window_hidden_to_tray_ && !is_minimized;
        if (state_.audio_engine) {
            state_.audio_engine->set_visualizer_active(ui_visible);
        }

        drain_pending_dialogs();
        state_.tick(dt_sec);
        process_mpris_and_tray();
        process_single_instance_ipc();

        if (!ui_visible || !backend_ || !backend_->hwnd) {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 40, QS_ALLINPUT);
            continue;
        }

        // Handle Direct3D 9 lost device recovery (e.g. Win7 Ctrl+Alt+Del lock screen / UAC switch)
        if (backend_->renderer == WinRendererKind::D3D9Hal && backend_->d3d9_dev && backend_->d3d9_device_lost) {
            HRESULT coop = backend_->d3d9_dev->TestCooperativeLevel();
            if (coop == D3DERR_DEVICELOST) {
                MsgWaitForMultipleObjects(0, nullptr, FALSE, 25, QS_ALLINPUT);
                continue;
            }
            if (coop == D3DERR_DEVICENOTRESET) {
                backend_->reset_d3d9_device();
            }
            backend_->d3d9_device_lost = false;
        }

        // Handle pending swapchain / backbuffer resize
        if (backend_->pending_resize_w > 0 && backend_->pending_resize_h > 0) {
            const UINT rw = backend_->pending_resize_w;
            const UINT rh = backend_->pending_resize_h;
            backend_->pending_resize_w = 0;
            backend_->pending_resize_h = 0;

            if (backend_->renderer == WinRendererKind::D3D9Hal && backend_->d3d9_dev) {
                backend_->d3d9_pp.BackBufferWidth  = rw;
                backend_->d3d9_pp.BackBufferHeight = rh;
                backend_->reset_d3d9_device();
            } else if (backend_->renderer == WinRendererKind::D3D11 && backend_->dx11_swapchain) {
                backend_->cleanup_dx11_rtv();
                backend_->dx11_swapchain->ResizeBuffers(0, rw, rh, DXGI_FORMAT_UNKNOWN, 0);
                backend_->create_dx11_rtv();
            }
        }

        sync_gpu_textures_and_hibernation();

        RECT cli_rc{};
        GetClientRect(backend_->hwnd, &cli_rc);
        const int win_w = std::max(1, static_cast<int>(cli_rc.right - cli_rc.left));
        const int win_h = std::max(1, static_cast<int>(cli_rc.bottom - cli_rc.top));
        state_.ui_scale = compute_effective_ui_scale(static_cast<float>(win_w), static_cast<float>(win_h));

        const ThemeDefinition& theme_def = ThemeRegistry::instance().resolve(state_.active_theme_key, state_.theme_id);
        apply_imgui_theme(theme_def, state_.ui_scale, state_.aero_tint_preset, state_.aero_glass_opacity);
        ThemePalette pal = resolve_theme_palette(theme_def, state_.aero_tint_preset, state_.aero_glass_opacity);

        wayland_blur_.update(pal.translucent_window && pal.compositor_blur, win_w, win_h);

        if (backend_->renderer == WinRendererKind::D3D9Hal) {
            ImGui_ImplDX9_NewFrame();
        } else {
            ImGui_ImplDX11_NewFrame();
        }
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        build_ui_frame(pal);
        ImGui::Render();

        float clear_r = 0.08f, clear_g = 0.10f, clear_b = 0.13f, clear_a = 1.0f;
        if (pal.translucent_window && wayland_blur_.has_compositor_blur()) {
            // Real Windows 7 DWM Aero Glass active: clear with translucent premultiplied tint
            const float a = std::clamp(pal.glass_opacity * 0.55f, 0.16f, 0.80f);
            clear_r = pal.tint_r * a;
            clear_g = pal.tint_g * a;
            clear_b = pal.tint_b * a;
            clear_a = a;
        } else {
            ImVec4 cc = ImGui::ColorConvertU32ToFloat4(pal.bg_main);
            clear_r = cc.x;
            clear_g = cc.y;
            clear_b = cc.z;
            clear_a = 1.0f;
        }

        if (backend_->renderer == WinRendererKind::D3D9Hal && backend_->d3d9_dev) {
            const D3DCOLOR d9_clear = D3DCOLOR_COLORVALUE(clear_r, clear_g, clear_b, clear_a);
            backend_->d3d9_dev->Clear(0, nullptr, D3DCLEAR_TARGET, d9_clear, 1.0f, 0);
            if (SUCCEEDED(backend_->d3d9_dev->BeginScene())) {
                ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
                backend_->d3d9_dev->EndScene();
            }
            HRESULT hr = backend_->d3d9_dev->Present(nullptr, nullptr, nullptr, nullptr);
            if (hr == D3DERR_DEVICELOST) {
                backend_->d3d9_device_lost = true;
            }
        } else if (backend_->renderer == WinRendererKind::D3D11 && backend_->dx11_ctx && backend_->dx11_swapchain) {
            const float rgba[4] = {clear_r, clear_g, clear_b, clear_a};
            if (backend_->dx11_rtv) {
                backend_->dx11_ctx->OMSetRenderTargets(1, &backend_->dx11_rtv, nullptr);
                backend_->dx11_ctx->ClearRenderTargetView(backend_->dx11_rtv, rgba);
            }
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            backend_->dx11_swapchain->Present(1, 0);
        }

        // Low-strain legacy hardware pacing: drop to ~20 FPS while idle/stopped, waking instantly on input
        if (backend_->active_hold_frames > 0) {
            backend_->active_hold_frames--;
        } else if (!any_popup_open_ &&
                   state_.playback_status != PlaybackStatus::Playing &&
                   !state_.scanner.is_scanning() &&
                   !state_.mir_indexer.is_indexing()) {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 45, QS_ALLINPUT);
        }
    }
    return 0;
}

void AppWindow::backend_shutdown() {
    if (!backend_) return;

    destroy_all_gpu_textures();
    wayland_blur_.shutdown();

    if (ImGui::GetCurrentContext()) {
        if (backend_->renderer == WinRendererKind::D3D9Hal) {
            ImGui_ImplDX9_Shutdown();
        } else if (backend_->renderer == WinRendererKind::D3D11) {
            ImGui_ImplDX11_Shutdown();
        }
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
    }

    if (backend_->d3d9_dev) {
        backend_->d3d9_dev->Release();
        backend_->d3d9_dev = nullptr;
    }
    if (backend_->d3d9) {
        backend_->d3d9->Release();
        backend_->d3d9 = nullptr;
    }

    backend_->cleanup_dx11_rtv();
    if (backend_->dx11_swapchain) {
        backend_->dx11_swapchain->Release();
        backend_->dx11_swapchain = nullptr;
    }
    if (backend_->dx11_ctx) {
        backend_->dx11_ctx->Release();
        backend_->dx11_ctx = nullptr;
    }
    if (backend_->dx11_dev) {
        backend_->dx11_dev->Release();
        backend_->dx11_dev = nullptr;
    }
    if (backend_->d3d11_dll) {
        FreeLibrary(backend_->d3d11_dll);
        backend_->d3d11_dll = nullptr;
    }

    if (backend_->hwnd) {
        SetWindowLongPtrW(backend_->hwnd, GWLP_USERDATA, 0);
        DestroyWindow(backend_->hwnd);
        backend_->hwnd = nullptr;
    }
    if (backend_->icon_big) {
        DestroyIcon(backend_->icon_big);
        backend_->icon_big = nullptr;
    }
    if (backend_->icon_small) {
        DestroyIcon(backend_->icon_small);
        backend_->icon_small = nullptr;
    }

    backend_->renderer = WinRendererKind::None;
    delete backend_;
    backend_ = nullptr;
}

} // namespace xcm

#endif // _WIN32
