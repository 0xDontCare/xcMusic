// =============================================================================
// xcMusic — Windows 7 SP1 x64 Session-1 Desktop Test & Automation Agent
// Cross-compiled on Fedora Linux via x86_64-w64-mingw32-g++ (-D_WIN32_WINNT=0x0601)
// Runs in the interactive logged-in user session (Session 1) and polls Z:\jobs\*.job
// =============================================================================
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
#include <mmsystem.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace {

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::string trim_str(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::wstring parent_dir(const std::wstring& p) {
    size_t pos = p.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : p.substr(0, pos);
}

bool read_utf8_file(const std::wstring& path, std::string& out) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (sz < 0) {
        std::fclose(f);
        return false;
    }
    out.resize(static_cast<size_t>(sz));
    if (sz > 0) {
        size_t got = std::fread(out.data(), 1, static_cast<size_t>(sz), f);
        out.resize(got);
    }
    std::fclose(f);
    return true;
}

bool write_utf8_atomic(const std::wstring& path, const std::string& content) {
    std::wstring tmp = path + L".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) return false;
    if (!content.empty()) {
        std::fwrite(content.data(), 1, content.size(), f);
    }
    std::fflush(f);
    std::fclose(f);
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(path.c_str());
        return MoveFileW(tmp.c_str(), path.c_str()) != 0;
    }
    return true;
}

bool query_dwm_enabled() {
    HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    if (!dwm) return false;
    using PFN_DwmIsCompositionEnabled = HRESULT(WINAPI*)(BOOL*);
    auto fn = reinterpret_cast<PFN_DwmIsCompositionEnabled>(
        reinterpret_cast<void*>(GetProcAddress(dwm, "DwmIsCompositionEnabled")));
    BOOL enabled = FALSE;
    bool ok = (fn && SUCCEEDED(fn(&enabled)) && enabled != FALSE);
    FreeLibrary(dwm);
    return ok;
}

bool capture_desktop_bmp(const std::wstring& out_bmp_path) {
    int w = GetSystemMetrics(SM_CXSCREEN);
    int h = GetSystemMetrics(SM_CYSCREEN);
    if (w <= 0 || h <= 0) return false;

    HDC screen_dc = GetDC(nullptr);
    if (!screen_dc) return false;
    HDC mem_dc = CreateCompatibleDC(screen_dc);
    HBITMAP bmp = CreateCompatibleBitmap(screen_dc, w, h);
    if (!mem_dc || !bmp) {
        if (bmp) DeleteObject(bmp);
        if (mem_dc) DeleteDC(mem_dc);
        ReleaseDC(nullptr, screen_dc);
        return false;
    }

    HGDIOBJ old_obj = SelectObject(mem_dc, bmp);
    BitBlt(mem_dc, 0, 0, w, h, screen_dc, 0, 0, SRCCOPY | CAPTUREBLT);

    BITMAPINFOHEADER bi{};
    bi.biSize        = sizeof(BITMAPINFOHEADER);
    bi.biWidth       = w;
    bi.biHeight      = h; // Bottom-up standard 24-bit BMP
    bi.biPlanes      = 1;
    bi.biBitCount    = 24;
    bi.biCompression = BI_RGB;

    const size_t stride = ((static_cast<size_t>(w) * 3u + 3u) & ~3u);
    const size_t img_sz = stride * static_cast<size_t>(h);
    std::vector<uint8_t> pixels(img_sz, 0);

    BITMAPINFO bmi{};
    bmi.bmiHeader = bi;
    int got = GetDIBits(mem_dc, bmp, 0, static_cast<UINT>(h), pixels.data(), &bmi, DIB_RGB_COLORS);

    SelectObject(mem_dc, old_obj);
    DeleteObject(bmp);
    DeleteDC(mem_dc);
    ReleaseDC(nullptr, screen_dc);

    if (got == 0) return false;

    BITMAPFILEHEADER bfh{};
    bfh.bfType    = 0x4D42; // 'BM'
    bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bfh.bfSize    = static_cast<DWORD>(bfh.bfOffBits + img_sz);

    FILE* f = _wfopen(out_bmp_path.c_str(), L"wb");
    if (!f) return false;
    std::fwrite(&bfh, sizeof(bfh), 1, f);
    std::fwrite(&bi, sizeof(bi), 1, f);
    std::fwrite(pixels.data(), 1, pixels.size(), f);
    std::fflush(f);
    std::fclose(f);
    return true;
}

struct ClosePidCtx {
    DWORD pid = 0;
    int   sent = 0;
};

BOOL CALLBACK close_windows_for_pid_cb(HWND hwnd, LPARAM lparam) {
    auto* ctx = reinterpret_cast<ClosePidCtx*>(lparam);
    DWORD wpid = 0;
    GetWindowThreadProcessId(hwnd, &wpid);
    if (wpid == ctx->pid && IsWindowVisible(hwnd)) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
        ctx->sent++;
    }
    return TRUE;
}

void terminate_process_tree(DWORD root_pid) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                if (pe.th32ParentProcessID == root_pid && pe.th32ProcessID != root_pid) {
                    terminate_process_tree(pe.th32ProcessID);
                }
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }
    HANDLE hp = OpenProcess(PROCESS_TERMINATE, FALSE, root_pid);
    if (hp) {
        TerminateProcess(hp, 0xDEAD0001u);
        CloseHandle(hp);
    }
}

std::vector<wchar_t> build_merged_env_block(const std::string& extra_env_utf8) {
    struct CaseInsensitiveLess {
        bool operator()(const std::wstring& a, const std::wstring& b) const {
            return _wcsicmp(a.c_str(), b.c_str()) < 0;
        }
    };
    std::map<std::wstring, std::wstring, CaseInsensitiveLess> env_map;

    LPWCH cur_env = GetEnvironmentStringsW();
    if (cur_env) {
        const wchar_t* p = cur_env;
        while (*p) {
            std::wstring entry(p);
            p += entry.size() + 1;
            if (!entry.empty() && entry[0] == L'=') continue; // Skip cmd per-drive hidden vars
            size_t eq = entry.find(L'=');
            if (eq != std::wstring::npos && eq > 0) {
                env_map[entry.substr(0, eq)] = entry.substr(eq + 1);
            }
        }
        FreeEnvironmentStringsW(cur_env);
    }

    size_t start = 0;
    while (start < extra_env_utf8.size()) {
        size_t semi = extra_env_utf8.find(';', start);
        std::string item = (semi == std::string::npos)
                               ? extra_env_utf8.substr(start)
                               : extra_env_utf8.substr(start, semi - start);
        item = trim_str(item);
        size_t eq = item.find('=');
        if (eq != std::string::npos && eq > 0) {
            std::wstring k = utf8_to_wide(item.substr(0, eq));
            std::wstring v = utf8_to_wide(item.substr(eq + 1));
            if (!k.empty()) env_map[k] = v;
        }
        if (semi == std::string::npos) break;
        start = semi + 1;
    }

    std::vector<wchar_t> block;
    for (const auto& kv : env_map) {
        std::wstring line = kv.first + L"=" + kv.second;
        block.insert(block.end(), line.begin(), line.end());
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
}

struct JobSpec {
    std::string id;
    std::string cmd;
    std::string workdir;
    std::string env;
    DWORD       timeout_ms          = 120000;
    DWORD       screenshot_after_ms = 0;
    bool        close_graceful      = false;
};

JobSpec parse_job_spec(const std::string& raw, const std::string& fallback_id) {
    JobSpec j{};
    j.id = fallback_id;
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t nl = raw.find('\n', pos);
        std::string line = (nl == std::string::npos) ? raw.substr(pos) : raw.substr(pos, nl - pos);
        pos = (nl == std::string::npos) ? raw.size() : (nl + 1);
        line = trim_str(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = trim_str(line.substr(0, eq));
        std::string v = trim_str(line.substr(eq + 1));
        if (k == "id" && !v.empty())               j.id = v;
        else if (k == "cmd")                       j.cmd = v;
        else if (k == "workdir")                   j.workdir = v;
        else if (k == "env")                       j.env = v;
        else if (k == "timeout_ms")                j.timeout_ms = static_cast<DWORD>(std::strtoul(v.c_str(), nullptr, 10));
        else if (k == "screenshot_after_ms")       j.screenshot_after_ms = static_cast<DWORD>(std::strtoul(v.c_str(), nullptr, 10));
        else if (k == "close_graceful")            j.close_graceful = (v == "1" || v == "true");
    }
    return j;
}

void execute_job(const std::wstring& base_dir, const std::wstring& job_file, const std::wstring& job_name) {
    std::wstring running_file = job_file + L".running";
    if (!MoveFileExW(job_file.c_str(), running_file.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        return;
    }

    std::string raw;
    if (!read_utf8_file(running_file, raw)) {
        DeleteFileW(running_file.c_str());
        return;
    }
    DeleteFileW(running_file.c_str());

    std::string fallback_id = wide_to_utf8(job_name);
    if (fallback_id.size() > 4 && fallback_id.substr(fallback_id.size() - 4) == ".job") {
        fallback_id.resize(fallback_id.size() - 4);
    }
    JobSpec job = parse_job_spec(raw, fallback_id);

    const std::wstring results_dir = base_dir + L"\\results";
    CreateDirectoryW(results_dir.c_str(), nullptr);

    const std::wstring id_w       = utf8_to_wide(job.id);
    const std::wstring stdout_p   = results_dir + L"\\" + id_w + L".stdout.txt";
    const std::wstring stderr_p   = results_dir + L"\\" + id_w + L".stderr.txt";
    const std::wstring bmp_p      = results_dir + L"\\" + id_w + L".bmp";
    const std::wstring done_p     = results_dir + L"\\" + id_w + L".done";

    DeleteFileW(done_p.c_str());
    DeleteFileW(bmp_p.c_str());

    SECURITY_ATTRIBUTES sa{};
    sa.nLength              = sizeof(sa);
    sa.lpSecurityDescriptor = nullptr;
    sa.bInheritHandle       = TRUE;

    HANDLE h_out = CreateFileW(stdout_p.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    HANDLE h_err = CreateFileW(stderr_p.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);

    STARTUPINFOW si{};
    si.cb         = sizeof(si);
    si.dwFlags    = STARTF_USESTDHANDLES;
    si.hStdOutput = (h_out != INVALID_HANDLE_VALUE) ? h_out : nullptr;
    si.hStdError  = (h_err != INVALID_HANDLE_VALUE) ? h_err : nullptr;
    si.hStdInput  = GetStdHandle(STD_INPUT_HANDLE);

    std::wstring cmd_w = utf8_to_wide(job.cmd);
    std::vector<wchar_t> cmd_buf(cmd_w.begin(), cmd_w.end());
    cmd_buf.push_back(L'\0');

    std::wstring wdir_w = job.workdir.empty() ? base_dir : utf8_to_wide(job.workdir);
    std::vector<wchar_t> env_block;
    LPVOID env_ptr = nullptr;
    if (!job.env.empty()) {
        env_block = build_merged_env_block(job.env);
        env_ptr   = env_block.data();
    }

    PROCESS_INFORMATION pi{};
    const DWORD t0 = GetTickCount();
    BOOL created = CreateProcessW(
        nullptr,
        cmd_buf.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_UNICODE_ENVIRONMENT,
        env_ptr,
        wdir_w.c_str(),
        &si,
        &pi);

    if (h_out != INVALID_HANDLE_VALUE) CloseHandle(h_out);
    if (h_err != INVALID_HANDLE_VALUE) CloseHandle(h_err);

    if (!created) {
        DWORD err = GetLastError();
        char msg[512];
        std::snprintf(msg, sizeof(msg),
                      "status=launch_failed\nwin32_error=%lu\nexit_code=-1\nexit_hex=0xFFFFFFFF\ntimed_out=0\nelapsed_ms=0\n",
                      static_cast<unsigned long>(err));
        write_utf8_atomic(done_p, msg);
        return;
    }

    bool screenshot_taken = false;
    bool timed_out        = false;
    DWORD exit_code       = 0;

    if (job.screenshot_after_ms > 0 && job.screenshot_after_ms < job.timeout_ms) {
        DWORD w1 = WaitForSingleObject(pi.hProcess, job.screenshot_after_ms);
        capture_desktop_bmp(bmp_p);
        screenshot_taken = true;
        if (w1 == WAIT_TIMEOUT) {
            DWORD rem = job.timeout_ms - job.screenshot_after_ms;
            if (WaitForSingleObject(pi.hProcess, rem) == WAIT_TIMEOUT) {
                timed_out = true;
            }
        }
    } else {
        if (WaitForSingleObject(pi.hProcess, job.timeout_ms) == WAIT_TIMEOUT) {
            timed_out = true;
        }
        if (job.screenshot_after_ms > 0 && !screenshot_taken) {
            capture_desktop_bmp(bmp_p);
            screenshot_taken = true;
        }
    }

    if (timed_out) {
        if (job.close_graceful) {
            ClosePidCtx cctx{pi.dwProcessId, 0};
            EnumWindows(&close_windows_for_pid_cb, reinterpret_cast<LPARAM>(&cctx));
            if (cctx.sent > 0 && WaitForSingleObject(pi.hProcess, 1500) == WAIT_OBJECT_0) {
                timed_out = false; // Exited cleanly on WM_CLOSE!
            }
        }
        if (timed_out) {
            terminate_process_tree(pi.dwProcessId);
            WaitForSingleObject(pi.hProcess, 2000);
        }
    }

    GetExitCodeProcess(pi.hProcess, &exit_code);
    const DWORD elapsed = GetTickCount() - t0;

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    char summary[512];
    std::snprintf(summary, sizeof(summary),
                  "status=ok\nexit_code=%ld\nexit_hex=0x%08lX\ntimed_out=%d\nscreenshot=%d\nelapsed_ms=%lu\n",
                  static_cast<long>(static_cast<int32_t>(exit_code)),
                  static_cast<unsigned long>(exit_code),
                  timed_out ? 1 : 0,
                  screenshot_taken ? 1 : 0,
                  static_cast<unsigned long>(elapsed));
    write_utf8_atomic(done_p, summary);
}

void write_heartbeat(const std::wstring& base_dir) {
    OSVERSIONINFOEXW osv{};
    osv.dwOSVersionInfoSize = sizeof(osv);
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
    GetVersionExW(reinterpret_cast<OSVERSIONINFOW*>(&osv));
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

    wchar_t comp[128] = {0};
    DWORD comp_len = 127;
    GetComputerNameW(comp, &comp_len);

    wchar_t user[128] = {0};
    DWORD user_len = 127;
    GetUserNameW(user, &user_len);

    DWORD session_id = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session_id);

    const int scr_w     = GetSystemMetrics(SM_CXSCREEN);
    const int scr_h     = GetSystemMetrics(SM_CYSCREEN);
    const bool dwm_on   = query_dwm_enabled();
    const UINT wave_cnt = waveOutGetNumDevs();

    SYSTEMTIME st{};
    GetLocalTime(&st);

    char buf[1024];
    std::snprintf(buf, sizeof(buf),
                  "agent_status=alive\n"
                  "os_version=%lu.%lu.%lu\n"
                  "service_pack=%s\n"
                  "computer=%s\n"
                  "user=%s\n"
                  "session_id=%lu\n"
                  "pid=%lu\n"
                  "screen=%dx%d\n"
                  "dwm_composition=%d\n"
                  "audio_waveout_devs=%u\n"
                  "local_time=%04u-%02u-%02uT%02u:%02u:%02u\n"
                  "tick_ms=%lu\n",
                  static_cast<unsigned long>(osv.dwMajorVersion),
                  static_cast<unsigned long>(osv.dwMinorVersion),
                  static_cast<unsigned long>(osv.dwBuildNumber),
                  wide_to_utf8(osv.szCSDVersion).c_str(),
                  wide_to_utf8(comp).c_str(),
                  wide_to_utf8(user).c_str(),
                  static_cast<unsigned long>(session_id),
                  static_cast<unsigned long>(GetCurrentProcessId()),
                  scr_w, scr_h,
                  dwm_on ? 1 : 0,
                  static_cast<unsigned int>(wave_cnt),
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
                  static_cast<unsigned long>(GetTickCount()));

    write_utf8_atomic(base_dir + L"\\agent\\heartbeat.txt", buf);
}

} // namespace

int WINAPI wWinMain(HINSTANCE /*hInst*/, HINSTANCE /*hPrev*/, LPWSTR lpCmd, int /*nShow*/) {
    // Suppress modal Windows Error Reporting / missing-DLL dialogs across all child test processes
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);

    HANDLE mtx = CreateMutexW(nullptr, FALSE, L"Local\\XcMusicWin7AgentSingleton");
    if (!mtx || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mtx) CloseHandle(mtx);
        return 0;
    }

    wchar_t exe_buf[4096] = {0};
    GetModuleFileNameW(nullptr, exe_buf, 4095);
    std::wstring base_dir;
    if (lpCmd && lpCmd[0] != L'\0') {
        std::wstring arg = utf8_to_wide(trim_str(wide_to_utf8(lpCmd)));
        if (arg.size() >= 2 && arg.front() == L'"' && arg.back() == L'"') {
            arg = arg.substr(1, arg.size() - 2);
        }
        while (arg.size() > 2 && (arg.back() == L'\\' || arg.back() == L'/')) {
            arg.pop_back();
        }
        base_dir = arg;
    }
    if (base_dir.empty()) {
        const std::wstring src_agent_dir = parent_dir(exe_buf);
        base_dir = parent_dir(src_agent_dir); // e.g., Z:\agent -> Z:
    }
    const std::wstring agent_dir = base_dir + L"\\agent";
    const std::wstring jobs_dir  = base_dir + L"\\jobs";

    CreateDirectoryW(jobs_dir.c_str(), nullptr);
    CreateDirectoryW((base_dir + L"\\results").c_str(), nullptr);

    DWORD last_hb = 0;
    for (;;) {
        const DWORD now = GetTickCount();
        if (last_hb == 0 || (now - last_hb) >= 5000u) {
            write_heartbeat(base_dir);
            last_hb = now;
        }

        // Shutdown sentinel if ever needed for upgrading xcm_win7_agent.exe while running
        std::wstring stop_flag = agent_dir + L"\\stop_agent.flag";
        if (GetFileAttributesW(stop_flag.c_str()) != INVALID_FILE_ATTRIBUTES) {
            DeleteFileW(stop_flag.c_str());
            break;
        }

        std::vector<std::wstring> job_names;
        WIN32_FIND_DATAW fd{};
        HANDLE hfind = FindFirstFileW((jobs_dir + L"\\*.job").c_str(), &fd);
        if (hfind != INVALID_HANDLE_VALUE) {
            do {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                    job_names.emplace_back(fd.cFileName);
                }
            } while (FindNextFileW(hfind, &fd));
            FindClose(hfind);
        }

        if (!job_names.empty()) {
            std::sort(job_names.begin(), job_names.end());
            for (const auto& jn : job_names) {
                execute_job(base_dir, jobs_dir + L"\\" + jn, jn);
            }
            write_heartbeat(base_dir);
            last_hb = GetTickCount();
        } else {
            Sleep(250);
        }
    }

    CloseHandle(mtx);
    return 0;
}
