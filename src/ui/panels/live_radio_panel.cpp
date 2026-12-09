#include "ui/app_window.hpp"
#include "audio/audio_engine.hpp"
#include "platform/platform_desktop.hpp"
#include "platform/platform_fs.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <imgui.h>

namespace xcm {

namespace {

void draw_imgui_qr_code(ImDrawList* dl,
                        ImVec2 top_left,
                        float target_px,
                        const net::QrCode& qr) {
    if (!dl || !qr.valid()) return;
    constexpr int kQuiet = 3;
    const int full_mods = qr.size + kQuiet * 2;
    const float cell = std::max(2.0f, std::floor(target_px / static_cast<float>(full_mods)));
    const float total_px = cell * static_cast<float>(full_mods);
    const ImVec2 p0(std::floor(top_left.x), std::floor(top_left.y));
    const ImVec2 p1(p0.x + total_px, p0.y + total_px);

    // Pure white quiet zone + crisp black modules for reliable smartphone camera scanning on any theme
    dl->AddRectFilled(p0, p1, IM_COL32(255, 255, 255, 255));
    dl->AddRect(p0, p1, IM_COL32(60, 68, 82, 255), 0.0f, 0, 1.0f);

    for (int y = 0; y < qr.size; ++y) {
        for (int x = 0; x < qr.size; ++x) {
            if (!qr.get(x, y)) continue;
            const float x0 = p0.x + static_cast<float>(x + kQuiet) * cell;
            const float y0 = p0.y + static_cast<float>(y + kQuiet) * cell;
            dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + cell, y0 + cell), IM_COL32(0, 0, 0, 255));
        }
    }
}

} // namespace

void AppWindow::render_live_radio_view(float width, float height, const ThemePalette& pal) {
    const float s = state_.ui_scale;
    const bool  live = state_.radio_service.is_broadcasting();
    const int   listeners = state_.radio_service.active_listener_count();
    const std::string base_url   = state_.radio_service.effective_base_url();
    const std::string stream_url = state_.radio_service.effective_stream_url();

    ImGui::BeginChild("##LiveRadioScroll", ImVec2(width, height), ImGuiChildFlags_None);
    ImGui::SetCursorPos(ImVec2(12.0f * s, 10.0f * s));
    ImGui::BeginGroup();

    // =========================================================================
    // 1. Live Broadcast Status & Primary Controls
    // =========================================================================
    ImGui::TextUnformatted("Live Internet Radio Broadcast (Ogg/Opus 48 kHz)");
    ImGui::SameLine();
    if (live) {
        ImGui::TextColored(ImVec4(0.95f, 0.30f, 0.32f, 1.0f),
                           "  [ON AIR — %d %s]",
                           listeners, listeners == 1 ? "listener" : "listeners");
    } else {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary), "  [Offline]");
    }

    ImGui::PushTextWrapPos(width - 28.0f * s);
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                       "Mirrors active host playback (Queue, Playlists, LAN peer tracks, and AutoDJ T1-T10) "
                       "from the Pre-EQ normalized mix. Local speaker volume, EQ, and Mute Local Speakers do not "
                       "affect remote listeners.");
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(1.0f, 4.0f * s));

    // Action row: Start/Stop Broadcast, Open Web Listener, Copy Stream URL, Mute Local Speakers
    if (live) {
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(185, 48, 52, 255));
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 255, 255, 255));
        if (ImGui::Button("[Stop Broadcast]", ImVec2(std::round(135.0f * s), std::round(26.0f * s)))) {
            state_.radio_service.stop_broadcast();
            state_.radio_ui_status_msg = "Live Radio broadcast stopped.";
        }
        ImGui::PopStyleColor(2);
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, pal.accent_primary);
        ImGui::PushStyleColor(ImGuiCol_Text, pal.text_on_accent);
        if (ImGui::Button("[Start Broadcast]", ImVec2(std::round(135.0f * s), std::round(26.0f * s)))) {
            state_.apply_radio_settings_from_ui(false);
            std::string err;
            if (state_.radio_service.start_broadcast(&err)) {
                state_.radio_ui_status_msg = "Broadcast started at " + state_.radio_service.effective_stream_url();
                state_.sync_radio_catalog_snapshot();
                state_.sync_radio_now_playing_snapshot(true);
            } else {
                state_.radio_ui_status_msg = err.empty() ? "Failed to start Live Radio." : ("Error: " + err);
            }
        }
        ImGui::PopStyleColor(2);
    }

    ImGui::SameLine(0.0f, 8.0f * s);
    ImGui::BeginDisabled(!live);
    if (ImGui::Button("[Open Web Listener]", ImVec2(std::round(145.0f * s), std::round(26.0f * s)))) {
        const std::string local_open = std::string(state_.radio_service.is_tls_active() ? "https://" : "http://") +
                                       "127.0.0.1:" + std::to_string(state_.radio_service.bound_port()) + "/";
        open_url_or_path_utf8(local_open);
    }
    ImGui::SameLine(0.0f, 6.0f * s);
    if (ImGui::Button("[Copy Stream URL]", ImVec2(std::round(135.0f * s), std::round(26.0f * s)))) {
        ImGui::SetClipboardText(stream_url.c_str());
        state_.radio_ui_status_msg = "Copied stream URL to clipboard: " + stream_url;
    }
    ImGui::EndDisabled();

    ImGui::SameLine(0.0f, 14.0f * s);
    bool mute_spk = state_.mute_local_speakers;
    if (ImGui::Checkbox("Mute Local Speakers", &mute_spk)) {
        state_.set_local_speakers_muted(mute_spk);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Silences your local speakers while Live Radio continues broadcasting at full normalized volume.");
    }

    if (live) {
        const DbRadioConfig live_cfg = state_.radio_service.get_config_snapshot();
        const uint16_t live_port     = state_.radio_service.bound_port();
        const auto lan_urls          = state_.radio_service.local_lan_base_urls();
        ImGui::Dummy(ImVec2(1.0f, 2.0f * s));
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                           "Web Listener: %s/    |    Direct Ogg/Opus Stream: %s",
                           base_url.c_str(), stream_url.c_str());
        if (lan_urls.size() > 1) {
            std::string all_urls;
            for (const auto& u : lan_urls) {
                if (!all_urls.empty()) all_urls += "  |  ";
                all_urls += u + "/";
            }
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                               "All LAN Addresses: %s", all_urls.c_str());
        }
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                           "Listening on: %s:%u  (%s)",
                           live_cfg.bind_address.c_str(),
                           static_cast<unsigned int>(live_port),
                           live_cfg.bind_address == "127.0.0.1" ? "Localhost only" : "All LAN interfaces");
    }

    // Inline Linux Firewall Setup card (zero startup subprocesses; Polkit only on explicit click)
    {
        const net::LanFirewallStatus fw = state_.radio_service.get_firewall_status();
        const DbRadioConfig fcfg        = state_.radio_service.get_config_snapshot();
        if (!state_.radio_bind_localhost && fcfg.bind_address != "127.0.0.1" &&
            fw.can_configure && !fw.verified_working) {
            ImGui::Dummy(ImVec2(1.0f, 4.0f * s));
            ImGui::PushTextWrapPos(width - 28.0f * s);
            ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.35f, 1.0f),
                               "Linux Firewall Setup: Allow TCP port %u through your firewall if other LAN devices cannot reach this radio stream.",
                               static_cast<unsigned int>(live ? state_.radio_service.bound_port() : fcfg.port));
            ImGui::PopTextWrapPos();

            ImGui::BeginDisabled(fw.busy);
            if (ImGui::SmallButton("[Allow Port in Firewall (One-Time)...]")) {
                state_.radio_service.allow_radio_port_in_firewall_async();
            }
            ImGui::EndDisabled();
            if (!fw.cli_fix_cmd.empty()) {
                ImGui::SameLine(0.0f, 8.0f * s);
                if (ImGui::SmallButton("[Copy Command]##RadioFw")) {
                    ImGui::SetClipboardText(fw.cli_fix_cmd.c_str());
                    state_.radio_ui_status_msg = "Copied Linux firewall command to clipboard.";
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", fw.cli_fix_cmd.c_str());
                }
            }
            ImGui::SameLine(0.0f, 8.0f * s);
            if (ImGui::SmallButton("[Dismiss]##RadioFw")) {
                state_.radio_service.dismiss_firewall_tip();
            }
        }
        if (!fw.last_action_msg.empty()) {
            ImGui::TextColored((!fw.verified_working && !fw.busy)
                                   ? ImVec4(0.95f, 0.45f, 0.35f, 1.0f)
                                   : ImVec4(0.30f, 0.88f, 0.48f, 1.0f),
                               "%s", fw.last_action_msg.c_str());
        }
    }

    if (!state_.radio_ui_status_msg.empty()) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                           "Status: %s", state_.radio_ui_status_msg.c_str());
    }

    ImGui::Dummy(ImVec2(1.0f, 6.0f * s));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(1.0f, 4.0f * s));

    // =========================================================================
    // 2. Broadcast & Transport Settings
    // =========================================================================
    if (ImGui::CollapsingHeader("Broadcast & Network Settings", ImGuiTreeNodeFlags_DefaultOpen)) {
        const float field_w = std::min(320.0f * s, std::max(160.0f * s, width * 0.36f));

        ImGui::SetNextItemWidth(field_w);
        ImGui::InputText("Station Name", state_.radio_station_name_input, sizeof(state_.radio_station_name_input));

        ImGui::SetNextItemWidth(field_w);
        ImGui::InputTextWithHint("Public URL (Optional)", "https://radio.example.com (for QR & Reverse Proxy)",
                                 state_.radio_public_url_input, sizeof(state_.radio_public_url_input));
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Leave blank to advertise your local LAN IP and port.\n"
                              "Set this when exposing xcMusic through Caddy, Nginx, Cloudflare Tunnel, or Tailscale.");
        }

        // Bitrate & Port row
        static constexpr int kBitrates[] = {96, 128, 160, 192};
        static const char* kBitrateLabels[] = {"96 kbps Opus", "128 kbps Opus (Balanced)", "160 kbps Opus", "192 kbps Opus (High)"};
        int br_idx = 1;
        for (int i = 0; i < 4; ++i) {
            if (state_.radio_bitrate_kbps <= kBitrates[i]) {
                br_idx = i;
                break;
            }
            br_idx = 3;
        }
        ImGui::SetNextItemWidth(std::round(190.0f * s));
        if (ImGui::Combo("Stream Bitrate", &br_idx, kBitrateLabels, 4)) {
            state_.radio_bitrate_kbps = kBitrates[br_idx];
        }
        ImGui::SameLine(0.0f, 16.0f * s);
        ImGui::SetNextItemWidth(std::round(100.0f * s));
        ImGui::InputInt("Radio Port", &state_.radio_port_input, 0, 0);
        state_.radio_port_input = std::clamp(state_.radio_port_input, 1024, 65535);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Dedicated port isolated from LAN Library Sharing (default 42880).");
        }

        // Stream visibility & bind scope
        ImGui::Checkbox("Public Stream (anyone with the link can listen)", &state_.radio_public_stream);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Enabled (default): open listening at / and /stream.ogg; remote controls still require a paired user.\n"
                              "Disabled (Private): listeners must authenticate with a paired user token to tune in.");
        }
        ImGui::SameLine(0.0f, 18.0f * s);
        ImGui::Checkbox("Bind Localhost Only (127.0.0.1)", &state_.radio_bind_localhost);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Recommended when fronting xcMusic with a local reverse proxy (Caddy/Nginx/Cloudflare Tunnel).");
        }

        // Transport Mode (Reverse-Proxy HTTP vs Direct mbedTLS HTTPS)
        static const char* kTlsModes[] = {
            "HTTP (LAN / Reverse Proxy)",
            "Direct HTTPS (Self-Signed QR-Pinned)",
            "Direct HTTPS (Custom PEM Cert & Key)"
        };
        ImGui::SetNextItemWidth(field_w);
        ImGui::Combo("Transport Security", &state_.radio_tls_mode, kTlsModes, 3);
        if (state_.radio_tls_mode == static_cast<int>(RadioTlsMode::DirectCustomPem)) {
            ImGui::SetNextItemWidth(field_w);
            ImGui::InputTextWithHint("TLS Cert PEM", "/path/to/fullchain.pem",
                                     state_.radio_custom_cert_input, sizeof(state_.radio_custom_cert_input));
            ImGui::SetNextItemWidth(field_w);
            ImGui::InputTextWithHint("TLS Key PEM", "/path/to/privkey.pem",
                                     state_.radio_custom_key_input, sizeof(state_.radio_custom_key_input));
        } else if (state_.radio_tls_mode == static_cast<int>(RadioTlsMode::DirectSelfSigned)) {
            const auto cfg = state_.radio_service.get_config_snapshot();
            if (!cfg.cert_fingerprint.empty()) {
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                   "TLS SHA-256 Pin: %.24s...", cfg.cert_fingerprint.c_str());
            }
        }

        if (ImGui::Button("[Save & Apply Settings]", ImVec2(std::round(170.0f * s), std::round(24.0f * s)))) {
            state_.apply_radio_settings_from_ui(true);
        }
        {
            const net::LanFirewallStatus fw_btn = state_.radio_service.get_firewall_status();
            if (!state_.radio_bind_localhost && fw_btn.can_configure && fw_btn.verified_working) {
                ImGui::SameLine(0.0f, 8.0f * s);
                ImGui::BeginDisabled(fw_btn.busy);
                if (ImGui::Button("[Firewall Setup...]", ImVec2(std::round(135.0f * s), std::round(24.0f * s)))) {
                    state_.radio_service.allow_radio_port_in_firewall_async();
                }
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Re-apply Linux firewall rule for TCP port %d if you switched networks or changed port.",
                                      state_.radio_port_input);
                }
            }
        }
        ImGui::SameLine(0.0f, 12.0f * s);
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                           "Library & host settings are strictly read-only from companion apps.");
    }

    ImGui::Dummy(ImVec2(1.0f, 6.0f * s));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(1.0f, 4.0f * s));

    // =========================================================================
    // 3. Companion Users, Permissions & QR Code Pairing
    // =========================================================================
    ImGui::TextUnformatted("Companion Users & Device Pairing (QR / One-Time Code)");
    ImGui::Dummy(ImVec2(1.0f, 3.0f * s));

    ImGui::SetNextItemWidth(std::round(170.0f * s));
    const bool enter_create = ImGui::InputTextWithHint(
        "##RadioNewUser", "Username (e.g. phone)",
        state_.radio_new_username_input, sizeof(state_.radio_new_username_input),
        ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine(0.0f, 8.0f * s);
    ImGui::Checkbox("Can Control##NewUser", &state_.radio_new_can_control);
    ImGui::SameLine(0.0f, 8.0f * s);
    ImGui::Checkbox("Can Download##NewUser", &state_.radio_new_can_download);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Opt-in: allows this user to download tracks (local + online LAN peers) for offline playback.");
    }
    ImGui::SameLine(0.0f, 10.0f * s);
    if (ImGui::Button("[+ Create User & Show QR]", ImVec2(std::round(175.0f * s), std::round(22.0f * s))) || enter_create) {
        std::string err;
        net::RadioPairingTicket ticket;
        if (state_.radio_service.create_user_and_pairing_ticket(
                state_.radio_new_username_input,
                state_.radio_new_can_control,
                state_.radio_new_can_download,
                ticket,
                &err)) {
            state_.radio_active_ticket      = std::move(ticket);
            state_.radio_show_active_ticket = true;
            state_.radio_new_username_input[0] = '\0';
            state_.radio_ui_status_msg = "Pairing code created for '" + state_.radio_active_ticket.username + "'.";
        } else {
            state_.radio_ui_status_msg = err.empty() ? "Failed to create user." : err;
        }
    }

    // Active QR Code & One-Time Pairing Code Panel
    if (state_.radio_show_active_ticket && state_.radio_active_ticket.qr.valid()) {
        const int64_t now_ts = static_cast<int64_t>(std::time(nullptr));
        const int64_t rem_sec = state_.radio_active_ticket.expires_at - now_ts;
        if (rem_sec <= 0) {
            state_.radio_show_active_ticket = false;
        } else {
            ImGui::Dummy(ImVec2(1.0f, 6.0f * s));
            const float qr_box_sz = std::round(188.0f * s);
            const float card_h    = qr_box_sz + std::round(24.0f * s);
            ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bg_recessed);
            ImGui::BeginChild("##RadioQrCard", ImVec2(std::max(360.0f * s, width - 34.0f * s), card_h),
                              ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
            {
                const ImVec2 win_pos = ImGui::GetWindowPos();
                const ImVec2 qr_pos(win_pos.x + std::round(12.0f * s), win_pos.y + std::round(10.0f * s));
                draw_imgui_qr_code(ImGui::GetWindowDrawList(), qr_pos, qr_box_sz, state_.radio_active_ticket.qr);

                ImGui::SetCursorPos(ImVec2(qr_box_sz + std::round(26.0f * s), std::round(12.0f * s)));
                ImGui::BeginGroup();
                ImGui::Text("One-Time Pairing for User: %s", state_.radio_active_ticket.username.c_str());
                ImGui::Dummy(ImVec2(1.0f, 4.0f * s));
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary),
                                   "Pairing Code:  %s", state_.radio_active_ticket.code.c_str());
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                   "Expires in %lld:%02lld  (single use)",
                                   static_cast<long long>(rem_sec / 60),
                                   static_cast<long long>(rem_sec % 60));
                ImGui::Dummy(ImVec2(1.0f, 6.0f * s));
                ImGui::PushTextWrapPos(std::max(200.0f * s, width - qr_box_sz - 72.0f * s));
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                   "Scan the QR code from the companion app or type the 8-character code manually.");
                ImGui::PopTextWrapPos();
                ImGui::Dummy(ImVec2(1.0f, 8.0f * s));
                if (ImGui::Button("[Copy Code]")) {
                    ImGui::SetClipboardText(state_.radio_active_ticket.code.c_str());
                    state_.radio_ui_status_msg = "Copied pairing code.";
                }
                ImGui::SameLine(0.0f, 6.0f * s);
                if (ImGui::Button("[Copy Pair URI]")) {
                    ImGui::SetClipboardText(state_.radio_active_ticket.pair_uri.c_str());
                    state_.radio_ui_status_msg = "Copied pairing URI.";
                }
                ImGui::SameLine(0.0f, 6.0f * s);
                if (ImGui::Button("[Dismiss]")) {
                    state_.radio_show_active_ticket = false;
                }
                ImGui::EndGroup();
            }
            ImGui::EndChild();
            ImGui::PopStyleColor();
        }
    }

    ImGui::Dummy(ImVec2(1.0f, 6.0f * s));

    // Registered Users Table
    const auto users = state_.radio_service.list_users();
    if (users.empty()) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                           "No companion users created yet. Create a user above to pair a mobile device or web remote.");
    } else if (ImGui::BeginTable("##RadioUsersTable", 6,
                                 ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp,
                                 ImVec2(std::max(360.0f * s, width - 34.0f * s), 0.0f))) {
        ImGui::TableSetupColumn("User",     ImGuiTableColumnFlags_WidthStretch, 1.4f);
        ImGui::TableSetupColumn("Control",  ImGuiTableColumnFlags_WidthFixed,   std::round(64.0f * s));
        ImGui::TableSetupColumn("Download", ImGuiTableColumnFlags_WidthFixed,   std::round(74.0f * s));
        ImGui::TableSetupColumn("Devices",  ImGuiTableColumnFlags_WidthFixed,   std::round(64.0f * s));
        ImGui::TableSetupColumn("Status",   ImGuiTableColumnFlags_WidthFixed,   std::round(74.0f * s));
        ImGui::TableSetupColumn("Actions",  ImGuiTableColumnFlags_WidthStretch, 1.8f);
        ImGui::TableHeadersRow();

        for (const auto& u : users) {
            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(u.user_id));

            ImGui::TableSetColumnIndex(0);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(u.username.c_str());

            ImGui::TableSetColumnIndex(1);
            bool ctrl = u.can_control;
            if (ImGui::Checkbox("##Ctrl", &ctrl)) {
                state_.radio_service.update_user_permissions(u.user_id, ctrl, u.can_download);
            }

            ImGui::TableSetColumnIndex(2);
            bool dl_ok = u.can_download;
            if (ImGui::Checkbox("##Dl", &dl_ok)) {
                state_.radio_service.update_user_permissions(u.user_id, u.can_control, dl_ok);
            }

            ImGui::TableSetColumnIndex(3);
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%d", u.active_sessions);

            ImGui::TableSetColumnIndex(4);
            ImGui::AlignTextToFramePadding();
            if (u.revoked) {
                ImGui::TextColored(ImVec4(0.95f, 0.42f, 0.42f, 1.0f), "Revoked");
            } else {
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.accent_primary), "Active");
            }

            ImGui::TableSetColumnIndex(5);
            ImGui::BeginDisabled(u.revoked);
            if (ImGui::SmallButton("[New QR]")) {
                net::RadioPairingTicket tk;
                std::string err;
                if (state_.radio_service.generate_pairing_ticket_for_user(u.user_id, tk, &err)) {
                    state_.radio_active_ticket      = std::move(tk);
                    state_.radio_show_active_ticket = true;
                } else {
                    state_.radio_ui_status_msg = err;
                }
            }
            ImGui::EndDisabled();
            ImGui::SameLine(0.0f, 4.0f * s);
            if (ImGui::SmallButton(u.revoked ? "[Restore]" : "[Revoke]")) {
                state_.radio_service.set_user_revoked(u.user_id, !u.revoked);
            }
            ImGui::SameLine(0.0f, 4.0f * s);
            if (ImGui::SmallButton("[Delete]")) {
                if (state_.radio_show_active_ticket && state_.radio_active_ticket.user_id == u.user_id) {
                    state_.radio_show_active_ticket = false;
                }
                state_.radio_service.delete_user(u.user_id);
            }

            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    // Recent Radio Activity Log
    const auto events = state_.radio_service.recent_events(8);
    if (!events.empty()) {
        ImGui::Dummy(ImVec2(1.0f, 8.0f * s));
        if (ImGui::CollapsingHeader("Recent Broadcast & Pairing Activity")) {
            for (auto it = events.rbegin(); it != events.rend(); ++it) {
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(pal.text_secondary),
                                   "• %s  %s",
                                   UiState::format_timestamp(it->timestamp_unix).c_str(),
                                   it->message.c_str());
            }
        }
    }

    ImGui::Dummy(ImVec2(1.0f, 12.0f * s));
    ImGui::EndGroup();
    ImGui::EndChild();
}

} // namespace xcm
