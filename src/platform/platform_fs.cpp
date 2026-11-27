#include "platform/platform_fs.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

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
#include <malloc.h>
#include <shellapi.h>
#include <shlobj.h>
#else
#include <spawn.h>
#include <unistd.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif
extern char** environ;
#endif

namespace xcm {

#ifdef _WIN32

std::wstring utf8_to_wide(std::string_view utf8) {
    if (utf8.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

std::string wide_to_utf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                     nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                        out.data(), needed, nullptr, nullptr);
    return out;
}

std::filesystem::path fs_from_utf8(std::string_view utf8_path) {
    return std::filesystem::path(utf8_to_wide(utf8_path));
}

std::string fs_to_utf8(const std::filesystem::path& p) {
    return wide_to_utf8(p.wstring());
}

std::FILE* fopen_utf8(const std::string& utf8_path, const char* mode) {
    if (utf8_path.empty() || !mode) return nullptr;
    const std::wstring wpath = utf8_to_wide(utf8_path);
    const std::wstring wmode = utf8_to_wide(mode);
    if (wpath.empty() || wmode.empty()) return nullptr;
    return _wfopen(wpath.c_str(), wmode.c_str());
}

bool is_file_writable_utf8(const std::string& utf8_path) {
    if (utf8_path.empty()) return false;
    const std::wstring wpath = utf8_to_wide(utf8_path);
    if (wpath.empty()) return false;
    DWORD attrs = GetFileAttributesW(wpath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return false;
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) return false;
    if ((attrs & FILE_ATTRIBUTE_READONLY) != 0) return false;

    HANDLE h = CreateFileW(wpath.c_str(),
                           GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr,
                           OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL,
                           nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    CloseHandle(h);
    return true;
}

#else // POSIX / Linux

std::filesystem::path fs_from_utf8(std::string_view utf8_path) {
    return std::filesystem::path(utf8_path);
}

std::string fs_to_utf8(const std::filesystem::path& p) {
    return p.string();
}

std::FILE* fopen_utf8(const std::string& utf8_path, const char* mode) {
    if (utf8_path.empty() || !mode) return nullptr;
    return std::fopen(utf8_path.c_str(), mode);
}

bool is_file_writable_utf8(const std::string& utf8_path) {
    if (utf8_path.empty()) return false;
    return ::access(utf8_path.c_str(), W_OK) == 0;
}

#endif

bool path_is_within_directory(const std::string& file_utf8, const std::string& dir_utf8) {
    if (file_utf8.empty() || dir_utf8.empty()) return false;
    namespace fs = std::filesystem;
    std::error_code ec_f, ec_d;

    const fs::path fp = fs_from_utf8(file_utf8);
    const fs::path dp = fs_from_utf8(dir_utf8);

    const fs::path canon_f = fs::weakly_canonical(fp, ec_f);
    const fs::path canon_d = fs::weakly_canonical(dp, ec_d);

    std::string f_norm = fs_to_utf8(ec_f ? fp : canon_f);
    std::string d_norm = fs_to_utf8(ec_d ? dp : canon_d);
    if (f_norm.empty() || d_norm.empty()) return false;

    std::replace(f_norm.begin(), f_norm.end(), '\\', '/');
    std::replace(d_norm.begin(), d_norm.end(), '\\', '/');

#ifdef _WIN32
    for (char& ch : f_norm) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    for (char& ch : d_norm) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
#endif

    if (d_norm.back() != '/') {
        d_norm.push_back('/');
    }
    return f_norm.rfind(d_norm, 0) == 0;
}

std::string path_to_file_uri(const std::string& utf8_path) {
    if (utf8_path.empty()) return {};
    static constexpr char kHex[] = "0123456789ABCDEF";

    std::string norm = utf8_path;
#ifdef _WIN32
    std::replace(norm.begin(), norm.end(), '\\', '/');
#endif

    std::string out;
    out.reserve(norm.size() + 16);
    if (norm.size() >= 2 && norm[0] == '/' && norm[1] == '/') {
        // Windows UNC path: //server/share/... -> file://server/share/...
        out = "file:";
    } else if (!norm.empty() && norm[0] == '/') {
        out = "file://";
    } else {
        // Windows drive path: C:/Music/... -> file:///C:/Music/...
        out = "file:///";
    }

    for (size_t i = 0; i < norm.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(norm[i]);
        const bool is_drive_colon = (i == 1 && norm.size() >= 2 && c == ':' &&
                                     std::isalpha(static_cast<unsigned char>(norm[0])));
        const bool unreserved =
            (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '/' || c == '-' || c == '.' || c == '_' || c == '~' || is_drive_colon;
        if (unreserved) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0x0F]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

std::vector<std::string> list_logical_drives() {
    std::vector<std::string> drives;
#ifdef _WIN32
    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if ((mask & (1u << i)) != 0) {
            char root[4] = {static_cast<char>('A' + i), ':', '\\', '\0'};
            drives.emplace_back(root);
        }
    }
#endif
    return drives;
}

std::vector<std::string> list_portable_device_roots() {
    std::vector<std::string> mounts;
#ifdef _WIN32
    wchar_t sys_dir[MAX_PATH] = {0};
    GetSystemDirectoryW(sys_dir, MAX_PATH);
    const wchar_t os_drive = (sys_dir[0] != L'\0') ? static_cast<wchar_t>(towupper(sys_dir[0])) : L'C';

    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if ((mask & (1u << i)) == 0) continue;
        wchar_t wroot[4] = {static_cast<wchar_t>(L'A' + i), L':', L'\\', L'\0'};
        UINT dtype = GetDriveTypeW(wroot);
        const bool is_non_os_fixed = (dtype == DRIVE_FIXED && static_cast<wchar_t>(L'A' + i) != os_drive);
        if (dtype == DRIVE_REMOVABLE || dtype == DRIVE_REMOTE || dtype == DRIVE_CDROM || is_non_os_fixed) {
            if (GetFileAttributesW(wroot) != INVALID_FILE_ATTRIBUTES) {
                mounts.push_back(wide_to_utf8(wroot));
            }
        }
    }
#else
    namespace fs = std::filesystem;
    std::error_code ec;
    std::vector<std::string> roots = {"/run/media", "/media", "/mnt"};
    if (const char* user_env = std::getenv("USER"); user_env && user_env[0] != '\0') {
        roots.insert(roots.begin(), std::string("/run/media/") + user_env);
    }
    for (const auto& r : roots) {
        if (!fs::exists(r, ec) || !fs::is_directory(r, ec)) continue;
        for (const auto& entry : fs::directory_iterator(r, fs::directory_options::skip_permission_denied, ec)) {
            if (entry.is_directory(ec)) {
                std::string p = entry.path().string();
                if (std::find(mounts.begin(), mounts.end(), p) == mounts.end()) {
                    mounts.push_back(std::move(p));
                }
            }
        }
    }
#endif
    return mounts;
}

std::string default_user_music_directory() {
#ifdef _WIN32
    PWSTR known_path = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Music, 0, nullptr, &known_path)) && known_path) {
        std::string res = wide_to_utf8(known_path);
        CoTaskMemFree(known_path);
        if (!res.empty()) return res;
    }
    if (const wchar_t* prof = _wgetenv(L"USERPROFILE"); prof && prof[0] != L'\0') {
        return fs_to_utf8(std::filesystem::path(prof) / L"Music");
    }
    return fs_to_utf8(std::filesystem::current_path());
#else
    if (const char* home = std::getenv("HOME"); home && home[0] != '\0') {
        return std::string(home) + "/Music";
    }
    std::error_code ec;
    return std::filesystem::current_path(ec).string();
#endif
}

std::filesystem::path temp_cover_cache_path(const char* ext) {
    const char* safe_ext = (ext && ext[0] != '\0') ? ext : ".img";
#ifdef _WIN32
    wchar_t tmp_buf[MAX_PATH + 1] = {0};
    DWORD n = GetTempPathW(MAX_PATH, tmp_buf);
    std::filesystem::path dir = (n > 0) ? std::filesystem::path(tmp_buf) : std::filesystem::path(L".");
    DWORD sid = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &sid);
    char fname[64];
    std::snprintf(fname, sizeof(fname), "xcmusic_cover_%lu%s", static_cast<unsigned long>(sid), safe_ext);
    return dir / fs_from_utf8(fname);
#else
    namespace fs = std::filesystem;
    std::error_code ec;
    const char* xdg_run = std::getenv("XDG_RUNTIME_DIR");
    fs::path dir = (xdg_run && xdg_run[0] != '\0' && fs::is_directory(xdg_run, ec))
                       ? fs::path(xdg_run)
                       : fs::temp_directory_path(ec);
    char fname[64];
    std::snprintf(fname, sizeof(fname), "xcmusic_cover_%u%s", static_cast<unsigned int>(::getuid()), safe_ext);
    return dir / fname;
#endif
}

bool open_url_or_path_utf8(const std::string& url_or_path) {
    if (url_or_path.empty()) return false;
#ifdef _WIN32
    const std::wstring wtarget = utf8_to_wide(url_or_path);
    if (wtarget.empty()) return false;
    HINSTANCE res = ShellExecuteW(nullptr, L"open", wtarget.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(res) > 32;
#else
    pid_t pid = 0;
    char prog[] = "xdg-open";
    std::string arg_copy = url_or_path;
    char* argv[] = {prog, arg_copy.data(), nullptr};
    return ::posix_spawnp(&pid, "xdg-open", nullptr, nullptr, argv, environ) == 0;
#endif
}

void release_unused_process_memory() noexcept {
#ifdef _WIN32
    ::_heapmin();
    if (HANDLE h_heap = ::GetProcessHeap()) {
        ::HeapCompact(h_heap, 0);
    }
#elif defined(__GLIBC__)
    ::malloc_trim(0);
#endif
}

} // namespace xcm
