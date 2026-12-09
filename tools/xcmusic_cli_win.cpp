// =============================================================================
// xcMusic-cli.exe — Thin Windows 7 SP1+ Console-Subsystem Launcher (Milestone N2.2)
//
// Because xcMusic.exe uses SUBSYSTEM:WINDOWS (-mwindows) so desktop launches do
// not flash a console window, running xcMusic.exe directly from cmd.exe / PowerShell
// returns immediately without waiting. xcMusic-cli.exe is a tiny SUBSYSTEM:CONSOLE
// shim that spawns sibling xcMusic.exe inheriting stdin/stdout/stderr and waits
// for its exit code (automatically passing --headless unless an info flag is given).
// =============================================================================
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WINVER
#define WINVER 0x0601
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>

#include <atomic>
#include <cstdio>
#include <string>
#include <vector>

namespace {

std::atomic<int> g_ctrl_c_count{0};

BOOL WINAPI ignore_ctrl_for_child(DWORD ctrl_type) {
    // Let the console-attached child xcMusic.exe handle Ctrl+C / Ctrl+Break gracefully
    // so it flushes SQLite and stops Live Radio cleanly. Allow a 3rd rapid Ctrl+C as an
    // emergency fallback so cmd.exe can never get stuck even if the child hangs.
    if (ctrl_type == CTRL_C_EVENT) {
        if (g_ctrl_c_count.fetch_add(1, std::memory_order_acq_rel) >= 2) {
            return FALSE;
        }
        return TRUE;
    }
    return (ctrl_type == CTRL_BREAK_EVENT) ? TRUE : FALSE;
}

bool is_real_console_handle(HANDLE h) noexcept {
    if (!h || h == INVALID_HANDLE_VALUE) return false;
    DWORD mode = 0;
    return GetConsoleMode(h, &mode) != 0;
}

std::wstring quote_win32_arg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring out;
    out.push_back(L'"');
    for (auto it = arg.begin();; ++it) {
        size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') {
            ++it;
            ++backslashes;
        }
        if (it == arg.end()) {
            out.append(backslashes * 2, L'\\');
            break;
        } else if (*it == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(backslashes, L'\\');
            out.push_back(*it);
        }
    }
    out.push_back(L'"');
    return out;
}

} // namespace

int main() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc <= 0) {
        std::fprintf(stderr, "[xcMusic-cli] Failed to parse Windows command line.\n");
        return 1;
    }

    wchar_t self_path[MAX_PATH * 4] = {0};
    const DWORD len = GetModuleFileNameW(nullptr, self_path, static_cast<DWORD>(sizeof(self_path) / sizeof(wchar_t)));
    if (len == 0 || len >= (sizeof(self_path) / sizeof(wchar_t))) {
        LocalFree(argv);
        std::fprintf(stderr, "[xcMusic-cli] Failed to resolve executable directory.\n");
        return 1;
    }

    std::wstring exe_dir(self_path, len);
    const size_t slash = exe_dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        exe_dir.resize(slash + 1);
    } else {
        exe_dir.clear();
    }
    const std::wstring target_exe = exe_dir + L"xcMusic.exe";

    bool has_explicit_mode_or_info = false;
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i] ? argv[i] : L"";
        if (a == L"--headless" || a == L"-h" || a == L"--help" ||
            a == L"-v" || a == L"--version" || a == L"--print-paths") {
            has_explicit_mode_or_info = true;
            break;
        }
    }

    std::wstring cmdline = quote_win32_arg(target_exe);
    if (!has_explicit_mode_or_info) {
        cmdline += L" --headless";
    }
    for (int i = 1; i < argc; ++i) {
        cmdline.push_back(L' ');
        cmdline += quote_win32_arg(argv[i] ? argv[i] : L"");
    }
    LocalFree(argv);

    std::vector<wchar_t> cmd_mut(cmdline.begin(), cmdline.end());
    cmd_mut.push_back(L'\0');

    HANDLE h_in  = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE h_out = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE h_err = GetStdHandle(STD_ERROR_HANDLE);

    // Detect whether xcMusic-cli.exe is running inside an interactive Win32 console (cmd.exe / PowerShell)
    // vs redirected pipes/files (CI, service logs, > file.txt).
    // IMPORTANT on Windows 7: xcMusic.exe is SUBSYSTEM:WINDOWS (-mwindows). Passing console pseudo-handles
    // via STARTF_USESTDHANDLES leaves the child detached from the console with invalid std handles!
    // When running interactively on a real console, omit STARTF_USESTDHANDLES and mark XCMUSIC_CLI_HOST=1
    // so xcMusic.exe cleanly calls AttachConsole(ATTACH_PARENT_PROCESS) and takes exclusive console ownership.
    const bool in_is_con  = is_real_console_handle(h_in);
    const bool out_is_con = is_real_console_handle(h_out);
    const bool err_is_con = is_real_console_handle(h_err);
    const bool all_interactive_console = in_is_con && out_is_con && err_is_con;

    SetEnvironmentVariableW(L"XCMUSIC_CLI_HOST", all_interactive_console ? L"1" : L"0");

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    BOOL inherit_handles = FALSE;
    if (!all_interactive_console) {
        si.dwFlags    = STARTF_USESTDHANDLES;
        si.hStdInput  = h_in;
        si.hStdOutput = h_out;
        si.hStdError  = h_err;
        inherit_handles = TRUE;
    }

    PROCESS_INFORMATION pi{};
    if (all_interactive_console) {
        SetConsoleCtrlHandler(ignore_ctrl_for_child, TRUE);
    }

    if (!CreateProcessW(target_exe.c_str(),
                        cmd_mut.data(),
                        nullptr,
                        nullptr,
                        inherit_handles,
                        0,
                        nullptr,
                        nullptr,
                        &si,
                        &pi)) {
        const DWORD err = GetLastError();
        std::fprintf(stderr, "[xcMusic-cli] Failed to launch xcMusic.exe (Win32 error %lu).\n",
                     static_cast<unsigned long>(err));
        return 1;
    }

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 0;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (all_interactive_console) {
        SetConsoleCtrlHandler(ignore_ctrl_for_child, FALSE);
    }
    return static_cast<int>(exit_code);
}
