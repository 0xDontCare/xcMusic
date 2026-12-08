#include "test_helpers.hpp"

#include "mpris/mpris_service.h"
#include "platform/single_instance.hpp"
#include "ui/app_window.hpp"

#include <chrono>
#include <cstdio>
#include <thread>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace xcm::test {

int run_suite_mpris() {
    // Phase 4 & 4.5 MPRIS2 D-Bus (including mpris:artUrl & xesam:discNumber) + StatusNotifierItem / DBusMenu
    xcm_mpris_service_t* mpris_test = xcm_mpris_create();
    if (!mpris_test) {
        std::fprintf(stderr, "[FAIL] Phase 4 xcm_mpris_create failed.\n");
        return 1;
    }

    xcm_mpris_state_t mstate{};
    mstate.playback_status = 1;
    mstate.loop_status     = 1;
    mstate.shuffle         = true;
    mstate.autodj_enabled  = true;
    mstate.window_visible  = true;
    mstate.volume          = 0.82;
    mstate.position_us     = 45000000;
    mstate.length_us       = 180000000;
    mstate.track_id        = 0x123456789ABCDEF0ULL;
    mstate.track_num       = 1;
    mstate.disc_num        = 1;
    mstate.bpm_int         = 124;
    std::snprintf(mstate.title,   sizeof(mstate.title),   "Čudna šuma (夜の曲)");
    std::snprintf(mstate.artist,  sizeof(mstate.artist),  "Кино & Đorđe");
    std::snprintf(mstate.album,   sizeof(mstate.album),   "Discovery");
    std::snprintf(mstate.art_url, sizeof(mstate.art_url), "file:///tmp/xcmusic_verify_cover.jpg");

    xcm_mpris_update_state(mpris_test, &mstate);
    xcm_mpris_emit_seeked(mpris_test, 50000000);
    xcm_mpris_poll(mpris_test);
    if (!xcm_mpris_verify_loopback(mpris_test)) {
        std::fprintf(stderr, "[FAIL] Phase 4 MPRIS2 & System Tray D-Bus loopback verification failed.\n");
        xcm_mpris_destroy(mpris_test);
        return 1;
    }
    xcm_mpris_destroy(mpris_test);

    // Verify Close-to-Tray minimization & window restore state transitions
    xcm::AppWindow test_win;
    test_win.state().close_to_tray = true;
    test_win.request_window_close_or_tray();
    if (!test_win.is_hidden_to_tray()) {
        std::fprintf(stderr, "[FAIL] Close-to-tray failed to hide window state.\n");
        return 1;
    }
    test_win.restore_from_tray();
    if (test_win.is_hidden_to_tray()) {
        std::fprintf(stderr, "[FAIL] Restore-from-tray failed to restore window state.\n");
        return 1;
    }

    std::printf("  [OK] Phase 4 Desktop Integration (MPRIS2 D-Bus, StatusNotifierItem + DBusMenu System Tray, Close-to-Tray)\n");

    // Phase 19: Cross-platform Single-Instance Lock + Local IPC Forwarding & Tray Restoration
    {
#ifdef _WIN32
        const unsigned long pid = static_cast<unsigned long>(_getpid());
#else
        const unsigned long pid = static_cast<unsigned long>(::getpid());
#endif
        const std::string test_id = "xcMusic_selftest_" + std::to_string(pid);

        xcm::SingleInstanceGuard primary;
        if (!primary.try_acquire_primary(test_id) || !primary.is_primary()) {
            std::fprintf(stderr, "[FAIL] Phase 19 primary SingleInstanceGuard acquisition failed.\n");
            return 1;
        }

        // Second guard for the same instance ID MUST fail to acquire primary
        xcm::SingleInstanceGuard secondary;
        if (secondary.try_acquire_primary(test_id) || secondary.is_primary()) {
            std::fprintf(stderr, "[FAIL] Phase 19 secondary SingleInstanceGuard unexpectedly acquired lock.\n");
            return 1;
        }

        // Forward multi-script UTF-8 paths (with spaces & Unicode) to primary via local IPC
        const std::vector<std::string> fwd_paths = {
            "/music/Daft Punk/01 One More Time.flac",
            "C:\\Music\\Đorđe_Кино_夜の曲.wav"
        };
        if (!xcm::SingleInstanceGuard::forward_to_primary(fwd_paths, test_id, 2500)) {
            std::fprintf(stderr, "[FAIL] Phase 19 forward_to_primary IPC delivery failed.\n");
            return 1;
        }

        std::vector<xcm::SingleInstanceMessage> msgs;
        for (int i = 0; i < 40 && msgs.empty(); ++i) {
            msgs = primary.poll_messages();
            if (msgs.empty()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
            }
        }
        if (msgs.size() != 1 || !msgs[0].activate_window || msgs[0].launch_paths != fwd_paths) {
            std::fprintf(stderr, "[FAIL] Phase 19 primary did not receive exact forwarded IPC payload (count=%zu).\n",
                         msgs.size());
            return 1;
        }

        // Verify AppWindow::process_single_instance_ipc() restores a window hidden to tray
        xcm::AppWindow ipc_win;
        ipc_win.set_single_instance(&primary);
        ipc_win.state().close_to_tray = true;
        ipc_win.request_window_close_or_tray();
        if (!ipc_win.is_hidden_to_tray()) {
            std::fprintf(stderr, "[FAIL] Phase 19 AppWindow did not hide to tray before IPC test.\n");
            return 1;
        }
        if (!xcm::SingleInstanceGuard::forward_to_primary({}, test_id, 2500)) {
            std::fprintf(stderr, "[FAIL] Phase 19 activation-only IPC delivery failed.\n");
            return 1;
        }
        for (int i = 0; i < 40 && ipc_win.is_hidden_to_tray(); ++i) {
            ipc_win.process_single_instance_ipc();
            if (ipc_win.is_hidden_to_tray()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
            }
        }
        ipc_win.set_single_instance(nullptr);
        if (ipc_win.is_hidden_to_tray()) {
            std::fprintf(stderr, "[FAIL] Phase 19 AppWindow::process_single_instance_ipc did not restore hidden window.\n");
            return 1;
        }

        // Release primary -> secondary can now cleanly acquire primary ownership
        primary.release();
        if (primary.is_primary() || !secondary.try_acquire_primary(test_id) || !secondary.is_primary()) {
            std::fprintf(stderr, "[FAIL] Phase 19 lock handover after primary.release() failed.\n");
            return 1;
        }
        secondary.release();
    }
    std::printf("  [OK] Phase 19 Single-Instance Startup Enforcement (OS Lock, Local IPC Forwarding & Tray Restore)\n");
    return 0;
}

} // namespace xcm::test
