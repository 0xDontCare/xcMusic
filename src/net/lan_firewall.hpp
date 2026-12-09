#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace xcm::net {

struct LanFirewallStatus {
    bool        busy             = false;
    bool        verified_working = false; // True once one-time setup succeeded or any LAN peer connected
    bool        can_configure    = false; // True on Linux when firewall-cmd + pkexec binaries exist
    std::string cli_fix_cmd;
    std::string last_action_msg;
};

// Pure file-existence check (`access()` only — spawns ZERO subprocesses, ZERO D-Bus/Polkit calls!).
LanFirewallStatus get_passive_linux_firewall_capabilities(uint16_t udp_discovery_port,
                                                          uint16_t tcp_https_port);

// Pure file-existence check for Live Radio TCP port (`access()` only — zero subprocesses / Polkit calls).
LanFirewallStatus get_passive_linux_radio_firewall_capabilities(uint16_t tcp_radio_port);

// Invoked ONLY when the user explicitly clicks `[Allow in Linux Firewall...]`:
// Runs a SINGLE `pkexec` root command (waiting for password input) that detects active
// firewalld LAN zones as root and opens `udp_discovery_port/udp` + `tcp_https_port/tcp`
// both immediately and `--permanent` with zero extra Polkit prompts.
bool allow_lan_ports_via_polkit(uint16_t udp_discovery_port,
                                uint16_t tcp_https_port,
                                std::string* out_msg = nullptr);

// Invoked ONLY when the user explicitly clicks `[Allow Port in Firewall...]` in Live Radio:
// Runs a SINGLE `pkexec` root command opening `tcp_radio_port/tcp` (runtime + `--permanent`).
bool allow_radio_port_via_polkit(uint16_t tcp_radio_port,
                                 std::string* out_msg = nullptr);

// Pure parser helper exposed for unit testing (`test_lan_mesh`):
bool firewalld_port_list_covers(const std::string& list_ports_output,
                                uint16_t port,
                                const std::string& proto);

} // namespace xcm::net
