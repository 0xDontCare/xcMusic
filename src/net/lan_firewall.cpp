#include "net/lan_firewall.hpp"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <sstream>

#ifndef _WIN32
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace xcm::net {

namespace {

#ifndef _WIN32
std::string trim_ascii(const std::string& s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

bool find_executable_in_path(const char* name, std::string& out_full_path) {
    if (!name || !*name) return false;
    if (std::strchr(name, '/') != nullptr) {
        if (::access(name, X_OK) == 0) {
            out_full_path = name;
            return true;
        }
        return false;
    }
    const char* path_env = std::getenv("PATH");
    std::string path_str = path_env ? path_env : "/usr/bin:/bin:/usr/sbin:/sbin";
    size_t start = 0;
    while (start <= path_str.size()) {
        size_t sep = path_str.find(':', start);
        std::string dir = (sep == std::string::npos)
                              ? path_str.substr(start)
                              : path_str.substr(start, sep - start);
        if (!dir.empty()) {
            std::string candidate = dir + "/" + name;
            if (::access(candidate.c_str(), X_OK) == 0) {
                out_full_path = std::move(candidate);
                return true;
            }
        }
        if (sep == std::string::npos) break;
        start = sep + 1;
    }
    return false;
}

bool run_process_capture(const std::vector<std::string>& argv,
                         int timeout_ms,
                         std::string& out_stdout,
                         int& out_exit_code) {
    out_stdout.clear();
    out_exit_code = -1;
    if (argv.empty()) return false;

    int pipefd[2] = {-1, -1};
    if (::pipe(pipefd) != 0) {
        return false;
    }

    pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        return false;
    }

    if (pid == 0) {
        ::close(pipefd[0]);
        int devnull = ::open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            ::dup2(devnull, STDIN_FILENO);
            if (devnull > STDERR_FILENO) ::close(devnull);
        }
        ::dup2(pipefd[1], STDOUT_FILENO);
        ::dup2(pipefd[1], STDERR_FILENO);
        if (pipefd[1] > STDERR_FILENO) {
            ::close(pipefd[1]);
        }

        std::vector<char*> c_args;
        c_args.reserve(argv.size() + 1);
        for (const auto& s : argv) {
            c_args.push_back(const_cast<char*>(s.c_str()));
        }
        c_args.push_back(nullptr);
        ::execvp(c_args[0], c_args.data());
        _exit(127);
    }

    ::close(pipefd[1]);
    int flags = ::fcntl(pipefd[0], F_GETFL, 0);
    if (flags >= 0) {
        ::fcntl(pipefd[0], F_SETFL, flags | O_NONBLOCK);
    }

    int elapsed_ms = 0;
    const int step_ms = 50;
    bool eof = false;
    while (!eof && (timeout_ms <= 0 || elapsed_ms < timeout_ms)) {
        struct pollfd pfd{};
        pfd.fd     = pipefd[0];
        pfd.events = POLLIN;
        int rc = ::poll(&pfd, 1, step_ms);
        if (rc > 0) {
            char buf[512];
            for (;;) {
                ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
                if (n > 0) {
                    if (out_stdout.size() < 16384) {
                        out_stdout.append(buf, static_cast<size_t>(n));
                    }
                } else if (n == 0) {
                    eof = true;
                    break;
                } else {
                    if (errno == EINTR) continue;
                    break;
                }
            }
            if (pfd.revents & (POLLHUP | POLLERR)) {
                eof = true;
            }
        } else if (rc == 0) {
            elapsed_ms += step_ms;
        } else if (errno != EINTR) {
            break;
        }
    }
    ::close(pipefd[0]);

    int status = 0;
    pid_t w = ::waitpid(pid, &status, WNOHANG);
    if (w == 0) {
        for (int i = 0; i < 15 && w == 0; ++i) {
            ::usleep(20000);
            w = ::waitpid(pid, &status, WNOHANG);
        }
        if (w == 0) {
            ::kill(pid, SIGKILL);
            ::waitpid(pid, &status, 0);
            return false;
        }
    }
    if (w < 0) return false;
    if (WIFEXITED(status)) {
        out_exit_code = WEXITSTATUS(status);
        return true;
    }
    return false;
}
#endif // !_WIN32

} // namespace

bool firewalld_port_list_covers(const std::string& list_ports_output,
                                uint16_t port,
                                const std::string& proto) {
    if (port == 0 || proto.empty()) return false;
    std::string want_proto = proto;
    for (char& c : want_proto) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }

    std::istringstream iss(list_ports_output);
    std::string tok;
    while (iss >> tok) {
        size_t slash = tok.find('/');
        if (slash == std::string::npos || slash == 0 || slash + 1 >= tok.size()) continue;
        std::string p_part  = tok.substr(0, slash);
        std::string pr_part = tok.substr(slash + 1);
        for (char& c : pr_part) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        if (pr_part != want_proto) continue;

        size_t dash = p_part.find('-');
        if (dash != std::string::npos) {
            char* e1 = nullptr;
            char* e2 = nullptr;
            long lo = std::strtol(p_part.substr(0, dash).c_str(), &e1, 10);
            long hi = std::strtol(p_part.substr(dash + 1).c_str(), &e2, 10);
            if (e1 && *e1 == '\0' && e2 && *e2 == '\0' && lo > 0 && hi >= lo && hi <= 65535) {
                if (static_cast<long>(port) >= lo && static_cast<long>(port) <= hi) {
                    return true;
                }
            }
        } else {
            char* e1 = nullptr;
            long exact = std::strtol(p_part.c_str(), &e1, 10);
            if (e1 && *e1 == '\0' && exact == static_cast<long>(port)) {
                return true;
            }
        }
    }
    return false;
}

LanFirewallStatus get_passive_linux_firewall_capabilities(uint16_t udp_discovery_port,
                                                          uint16_t tcp_https_port) {
    LanFirewallStatus st;
#ifdef _WIN32
    (void)udp_discovery_port;
    (void)tcp_https_port;
    st.verified_working = true;
    return st;
#else
    if (udp_discovery_port == 0 || tcp_https_port == 0) {
        return st;
    }
    std::string fw_cmd;
    std::string pkexec_path;
    const bool has_fw     = find_executable_in_path("firewall-cmd", fw_cmd);
    const bool has_pkexec = find_executable_in_path("pkexec", pkexec_path);
    st.can_configure = has_fw && has_pkexec;
    if (has_fw) {
        st.cli_fix_cmd =
            "sudo firewall-cmd --add-port=" + std::to_string(udp_discovery_port) + "/udp"
            " --add-port=" + std::to_string(tcp_https_port) + "/tcp --permanent"
            " && sudo firewall-cmd --reload";
    }
    return st;
#endif
}

bool allow_lan_ports_via_polkit(uint16_t udp_discovery_port,
                                uint16_t tcp_https_port,
                                std::string* out_msg) {
#ifdef _WIN32
    (void)udp_discovery_port;
    (void)tcp_https_port;
    if (out_msg) *out_msg = "Windows Firewall is managed directly by Windows.";
    return false;
#else
    if (udp_discovery_port == 0 || tcp_https_port == 0) {
        if (out_msg) *out_msg = "Invalid LAN port numbers.";
        return false;
    }

    std::string pkexec_path;
    std::string fw_cmd;
    if (!find_executable_in_path("pkexec", pkexec_path) ||
        !find_executable_in_path("firewall-cmd", fw_cmd)) {
        if (out_msg) *out_msg = "pkexec or firewall-cmd not found; please run ./configure_firewall.sh in a terminal.";
        return false;
    }

    // Everything runs inside ONE `pkexec /bin/sh -c` root invocation (uid=0):
    //   1. Checks `firewall-cmd --state`
    //   2. Enumerates active non-virtual LAN zones (`--get-active-zones` / `--get-default-zone`)
    //   3. Adds `<udp>/udp` and `<tcp>/tcp` both immediately and `--permanent`
    // Zero pre-checks or post-checks run outside `pkexec`, guaranteeing at most ONE Polkit prompt total.
    const std::string u_port = std::to_string(udp_discovery_port) + "/udp";
    const std::string t_port = std::to_string(tcp_https_port) + "/tcp";
    const std::string script =
        "set -e; FW=\"" + fw_cmd + "\"; "
        "if [ \"$(\"$FW\" --state 2>/dev/null || true)\" != \"running\" ]; then exit 0; fi; "
        "ZONES=\"\"; "
        "for line in $(\"$FW\" --get-active-zones 2>/dev/null | sed -n '/^[^[:space:]]/s/[[:space:]].*//p'); do "
        "  case \"$line\" in libvirt|libvirt-routed|docker|trusted|nm-shared|'') ;; *) ZONES=\"$ZONES $line\" ;; esac; "
        "done; "
        "if [ -z \"$ZONES\" ]; then ZONES=\"$(\"$FW\" --get-default-zone 2>/dev/null || true)\"; fi; "
        "for z in $ZONES; do "
        "  \"$FW\" --zone=\"$z\" --add-port=" + u_port + " --add-port=" + t_port + "; "
        "  \"$FW\" --zone=\"$z\" --permanent --add-port=" + u_port + " --add-port=" + t_port + "; "
        "done";

    std::string out;
    int rc = -1;
    if (!run_process_capture({pkexec_path, "/bin/sh", "-c", script}, 300000, out, rc) || rc != 0) {
        std::string detail = trim_ascii(out);
        if (out_msg) {
            *out_msg = detail.empty()
                           ? "Firewall authorization cancelled or timed out."
                           : ("Firewall setup cancelled/failed: " + detail);
        }
        return false;
    }

    if (out_msg) {
        *out_msg = "Opened " + u_port + " and " + t_port + " in firewalld (runtime + permanent)!";
    }
    return true;
#endif
}

LanFirewallStatus get_passive_linux_radio_firewall_capabilities(uint16_t tcp_radio_port) {
    LanFirewallStatus st;
#ifdef _WIN32
    (void)tcp_radio_port;
    st.verified_working = true;
    return st;
#else
    if (tcp_radio_port == 0) {
        return st;
    }
    std::string fw_cmd;
    std::string ufw_cmd;
    std::string pkexec_path;
    const bool has_fw     = find_executable_in_path("firewall-cmd", fw_cmd);
    const bool has_ufw    = !has_fw && find_executable_in_path("ufw", ufw_cmd);
    const bool has_pkexec = find_executable_in_path("pkexec", pkexec_path);
    st.can_configure = (has_fw || has_ufw) && has_pkexec;
    if (has_fw) {
        st.cli_fix_cmd =
            "sudo firewall-cmd --add-port=" + std::to_string(tcp_radio_port) + "/tcp --permanent"
            " && sudo firewall-cmd --reload";
    } else if (has_ufw) {
        st.cli_fix_cmd = "sudo ufw allow " + std::to_string(tcp_radio_port) + "/tcp";
    }
    return st;
#endif
}

bool allow_radio_port_via_polkit(uint16_t tcp_radio_port,
                                 std::string* out_msg) {
#ifdef _WIN32
    (void)tcp_radio_port;
    if (out_msg) *out_msg = "Windows Firewall is managed directly by Windows.";
    return false;
#else
    if (tcp_radio_port == 0) {
        if (out_msg) *out_msg = "Invalid Live Radio port number.";
        return false;
    }

    std::string pkexec_path;
    std::string fw_cmd;
    std::string ufw_cmd;
    const bool has_fw  = find_executable_in_path("firewall-cmd", fw_cmd);
    const bool has_ufw = find_executable_in_path("ufw", ufw_cmd);
    if (!find_executable_in_path("pkexec", pkexec_path) || (!has_fw && !has_ufw)) {
        if (out_msg) {
            *out_msg = "pkexec or firewall-cmd/ufw not found; run ./configure_firewall.sh --radio-port " +
                       std::to_string(tcp_radio_port) + " in a terminal.";
        }
        return false;
    }

    // Everything runs inside ONE `pkexec /bin/sh -c` root invocation (uid=0) -> at most ONE Polkit prompt.
    const std::string t_port = std::to_string(tcp_radio_port) + "/tcp";
    std::string script;
    if (has_fw) {
        script =
            "set -e; FW=\"" + fw_cmd + "\"; "
            "if [ \"$(\"$FW\" --state 2>/dev/null || true)\" = \"running\" ]; then "
            "  ZONES=\"\"; "
            "  for line in $(\"$FW\" --get-active-zones 2>/dev/null | sed -n '/^[^[:space:]]/s/[[:space:]].*//p'); do "
            "    case \"$line\" in libvirt|libvirt-routed|docker|trusted|nm-shared|'') ;; *) ZONES=\"$ZONES $line\" ;; esac; "
            "  done; "
            "  if [ -z \"$ZONES\" ]; then ZONES=\"$(\"$FW\" --get-default-zone 2>/dev/null || true)\"; fi; "
            "  for z in $ZONES; do "
            "    \"$FW\" --zone=\"$z\" --add-port=" + t_port + "; "
            "    \"$FW\" --zone=\"$z\" --permanent --add-port=" + t_port + "; "
            "  done; "
            "fi";
    } else {
        script = "set -e; \"" + ufw_cmd + "\" allow " + t_port;
    }

    std::string out;
    int rc = -1;
    if (!run_process_capture({pkexec_path, "/bin/sh", "-c", script}, 300000, out, rc) || rc != 0) {
        std::string detail = trim_ascii(out);
        if (out_msg) {
            *out_msg = detail.empty()
                           ? "Firewall authorization cancelled or timed out."
                           : ("Firewall setup cancelled/failed: " + detail);
        }
        return false;
    }

    if (out_msg) {
        *out_msg = "Opened Live Radio port " + t_port + " in Linux firewall (runtime + permanent)!";
    }
    return true;
#endif
}

} // namespace xcm::net
