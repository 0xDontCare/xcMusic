#!/usr/bin/env bash
# =============================================================================
# xcMusic — Linux Host Firewall Helper (firewalld / ufw)
#
# Opens (or removes) inbound LAN Federation ports on Linux with a SINGLE
# privilege prompt:
#   - 42870/udp : Peer Discovery Beacons (Multicast 239.255.88.67 & Broadcast)
#   - 42871/tcp : Mutual TLS 1.3 Pairing, Catalog Sync & HTTP 206 Streaming
#
# Usage:
#   ./configure_firewall.sh                       Allow LAN Mesh (42870/udp & 42871/tcp)
#   ./configure_firewall.sh --port 42871          Allow custom LAN HTTPS port + 42870/udp
#   ./configure_firewall.sh --radio               Also allow Live Radio port (42880/tcp)
#   ./configure_firewall.sh --radio-port 42880    Also allow custom Live Radio TCP port
#   ./configure_firewall.sh --status              Show active firewall status (non-interactive)
#   ./configure_firewall.sh --remove [--radio]    Remove xcMusic firewall rules
# =============================================================================
set -euo pipefail

SCRIPT_PATH="$(readlink -f "${BASH_SOURCE[0]}")"
ORIG_ARGS=("$@")
DISC_PORT=42870
HTTPS_PORT=42871
INCLUDE_RADIO=0
RADIO_PORT=42880
MODE="allow"

while [ $# -gt 0 ]; do
    case "$1" in
        --status)
            MODE="status"
            shift
            ;;
        --remove|--uninstall)
            MODE="remove"
            shift
            ;;
        --port)
            HTTPS_PORT="${2:?Missing port number after --port}"
            shift 2
            ;;
        --radio)
            INCLUDE_RADIO=1
            shift
            ;;
        --radio-port)
            INCLUDE_RADIO=1
            RADIO_PORT="${2:?Missing port number after --radio-port}"
            shift 2
            ;;
        -h|--help)
            echo "Usage: $0 [--status | --remove] [--port <lan_https_port>] [--radio | --radio-port <radio_tcp_port>]"
            exit 0
            ;;
        *)
            echo "[xcMusic] Unknown option: $1" >&2
            exit 2
            ;;
    esac
done

# Elevate ONCE for allow/remove so multiple firewall-cmd calls never trigger repeated prompts
if [ "${MODE}" != "status" ] && [ "$(id -u)" -ne 0 ]; then
    if [ -t 0 ] && command -v sudo >/dev/null 2>&1; then
        exec sudo "${SCRIPT_PATH}" "${ORIG_ARGS[@]}"
    elif command -v pkexec >/dev/null 2>&1; then
        exec pkexec "${SCRIPT_PATH}" "${ORIG_ARGS[@]}"
    elif command -v sudo >/dev/null 2>&1; then
        exec sudo "${SCRIPT_PATH}" "${ORIG_ARGS[@]}"
    else
        echo "[xcMusic] Error: root privileges required (neither sudo nor pkexec found)." >&2
        exit 1
    fi
fi

# 1. Fedora / RHEL / openSUSE (firewalld)
if command -v firewall-cmd >/dev/null 2>&1 && [ "$(firewall-cmd --state 2>/dev/null || true)" = "running" ]; then
    # Collect active non-virtual LAN zones (ignore libvirt/docker/trusted)
    ZONES=()
    while IFS= read -r line; do
        [ -n "${line}" ] || continue
        case "${line}" in
            " "*|$'\t'*) continue ;;
        esac
        z="${line%% *}"
        case "${z}" in
            libvirt|libvirt-routed|docker|trusted|nm-shared|"") continue ;;
            *) ZONES+=("${z}") ;;
        esac
    done < <(firewall-cmd --get-active-zones 2>/dev/null || true)

    if [ "${#ZONES[@]}" -eq 0 ]; then
        def_z="$(firewall-cmd --get-default-zone 2>/dev/null || true)"
        [ -n "${def_z}" ] && ZONES+=("${def_z}")
    fi

    if [ "${MODE}" = "status" ]; then
        echo "[xcMusic] firewalld is running. Active LAN zone(s): ${ZONES[*]}"
        if [ "$(id -u)" -eq 0 ] || (command -v pkcheck >/dev/null 2>&1 && pkcheck --action-id org.fedoraproject.FirewallD1.config.info --process "$$" >/dev/null 2>&1); then
            for z in "${ZONES[@]}"; do
                echo "  Zone '${z}' open ports: $(firewall-cmd --zone="${z}" --list-ports 2>/dev/null || echo '(none)')"
            done
        else
            echo "  (Run 'sudo $0 --status' to list open ports; unprivileged config inspection requires admin auth.)"
        fi
        exit 0
    fi

    if [ "${MODE}" = "remove" ]; then
        for z in "${ZONES[@]}"; do
            echo "[xcMusic] Removing ${DISC_PORT}/udp and ${HTTPS_PORT}/tcp from firewalld zone '${z}'..."
            firewall-cmd --zone="${z}" --remove-port="${DISC_PORT}/udp" --remove-port="${HTTPS_PORT}/tcp" || true
            firewall-cmd --zone="${z}" --permanent --remove-port="${DISC_PORT}/udp" --remove-port="${HTTPS_PORT}/tcp" || true
            if [ "${INCLUDE_RADIO}" -eq 1 ]; then
                echo "[xcMusic] Removing Live Radio ${RADIO_PORT}/tcp from firewalld zone '${z}'..."
                firewall-cmd --zone="${z}" --remove-port="${RADIO_PORT}/tcp" || true
                firewall-cmd --zone="${z}" --permanent --remove-port="${RADIO_PORT}/tcp" || true
            fi
        done
        echo "[xcMusic] Firewall rules removed."
        exit 0
    fi

    for z in "${ZONES[@]}"; do
        echo "[xcMusic] Allowing ${DISC_PORT}/udp (discovery) & ${HTTPS_PORT}/tcp (TLS 1.3) in firewalld zone '${z}'..."
        firewall-cmd --zone="${z}" --add-port="${DISC_PORT}/udp" --add-port="${HTTPS_PORT}/tcp"
        firewall-cmd --zone="${z}" --permanent --add-port="${DISC_PORT}/udp" --add-port="${HTTPS_PORT}/tcp"
        if [ "${INCLUDE_RADIO}" -eq 1 ]; then
            echo "[xcMusic] Allowing Live Radio ${RADIO_PORT}/tcp in firewalld zone '${z}'..."
            firewall-cmd --zone="${z}" --add-port="${RADIO_PORT}/tcp"
            firewall-cmd --zone="${z}" --permanent --add-port="${RADIO_PORT}/tcp"
        fi
    done
    echo "[xcMusic] Success: firewalld rules updated for xcMusic!"
    exit 0
fi

# 2. Ubuntu / Debian / Mint (ufw)
if command -v ufw >/dev/null 2>&1; then
    if [ "${MODE}" = "status" ]; then
        if [ "$(id -u)" -eq 0 ]; then
            ufw status
        else
            echo "[xcMusic] Run 'sudo $0 --status' to inspect ufw status."
        fi
        exit 0
    elif [ "${MODE}" = "remove" ]; then
        ufw delete allow "${DISC_PORT}/udp" || true
        ufw delete allow "${HTTPS_PORT}/tcp" || true
        if [ "${INCLUDE_RADIO}" -eq 1 ]; then
            ufw delete allow "${RADIO_PORT}/tcp" || true
        fi
        exit 0
    else
        echo "[xcMusic] Allowing ${DISC_PORT}/udp and ${HTTPS_PORT}/tcp via ufw..."
        ufw allow "${DISC_PORT}/udp" comment 'xcMusic LAN Discovery'
        ufw allow "${HTTPS_PORT}/tcp" comment 'xcMusic LAN TLS 1.3'
        if [ "${INCLUDE_RADIO}" -eq 1 ]; then
            echo "[xcMusic] Allowing Live Radio ${RADIO_PORT}/tcp via ufw..."
            ufw allow "${RADIO_PORT}/tcp" comment 'xcMusic Live Radio'
        fi
        exit 0
    fi
fi

echo "[xcMusic] No active firewalld or ufw installation detected."
