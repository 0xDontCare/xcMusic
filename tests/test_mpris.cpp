#include "test_helpers.hpp"

#include "mpris/mpris_service.h"
#include "ui/app_window.hpp"

#include <cstdio>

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
    return 0;
}

} // namespace xcm::test
