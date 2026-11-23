#ifndef XCMUSIC_MPRIS_SERVICE_H
#define XCMUSIC_MPRIS_SERVICE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct xcm_mpris_service xcm_mpris_service_t;

typedef enum xcm_mpris_cmd_type {
    XCM_MPRIS_CMD_NONE = 0,
    XCM_MPRIS_CMD_PLAY,
    XCM_MPRIS_CMD_PAUSE,
    XCM_MPRIS_CMD_PLAY_PAUSE,
    XCM_MPRIS_CMD_STOP,
    XCM_MPRIS_CMD_NEXT,
    XCM_MPRIS_CMD_PREV,
    XCM_MPRIS_CMD_SEEK_REL_US,     // arg_i64 = relative offset in microseconds
    XCM_MPRIS_CMD_SET_POS_US,      // arg_i64 = absolute position in microseconds
    XCM_MPRIS_CMD_SET_VOLUME,      // arg_f64 = volume in [0.0, 1.0]
    XCM_MPRIS_CMD_VOLUME_DELTA,    // arg_f64 = relative volume delta in [-1.0, +1.0]
    XCM_MPRIS_CMD_SET_LOOP_STATUS, // arg_i32 = 0 (Off), 1 (All/Playlist), 2 (One/Track)
    XCM_MPRIS_CMD_SET_SHUFFLE,     // arg_i32 = 0 or 1
    XCM_MPRIS_CMD_TOGGLE_AUTODJ,   // toggle AutoDJ engine
    XCM_MPRIS_CMD_RAISE_WINDOW,    // show & focus main window
    XCM_MPRIS_CMD_TOGGLE_WINDOW,   // left-click tray icon: restore/focus window
    XCM_MPRIS_CMD_OPEN_URI,        // str_arg = file path or URI
    XCM_MPRIS_CMD_QUIT             // full program quit
} xcm_mpris_cmd_type_t;

typedef struct xcm_mpris_command {
    xcm_mpris_cmd_type_t type;
    int64_t              arg_i64;
    double               arg_f64;
    int32_t              arg_i32;
    char                 str_arg[512];
} xcm_mpris_command_t;

typedef struct xcm_mpris_state {
    int      playback_status; // 0 = Stopped, 1 = Playing, 2 = Paused
    int      loop_status;     // 0 = Off ("None"), 1 = All ("Playlist"), 2 = One ("Track")
    bool     shuffle;
    bool     autodj_enabled;
    bool     window_visible;
    double   volume;          // 0.0 .. 1.0
    int64_t  position_us;     // microseconds
    int64_t  length_us;       // microseconds
    uint64_t track_id;
    int      track_num;
    int      disc_num;
    int      bpm_int;
    char     title[256];
    char     artist[256];
    char     album[256];
    char     genre[128];
    char     filepath[512];
    char     art_url[512];
} xcm_mpris_state_t;

xcm_mpris_service_t *xcm_mpris_create(void);
void                 xcm_mpris_destroy(xcm_mpris_service_t *svc);

// Poll non-blockingly for incoming D-Bus messages (MPRIS2 & StatusNotifierItem / dbusmenu)
void                 xcm_mpris_poll(xcm_mpris_service_t *svc);

// Pop the next queued command received from MPRIS2 or the System Tray (returns false when empty)
bool                 xcm_mpris_pop_command(xcm_mpris_service_t *svc, xcm_mpris_command_t *out_cmd);

// Synchronize current player state and broadcast D-Bus PropertiesChanged / Tray signals when changed
void                 xcm_mpris_update_state(xcm_mpris_service_t *svc, const xcm_mpris_state_t *state);

// Emit MPRIS2 Seeked(x Position) signal when user scrubs or seeks
void                 xcm_mpris_emit_seeked(xcm_mpris_service_t *svc, int64_t position_us);

// Query whether the D-Bus connection and StatusNotifierWatcher registration are active
bool                 xcm_mpris_is_connected(const xcm_mpris_service_t *svc);
bool                 xcm_mpris_is_tray_registered(const xcm_mpris_service_t *svc);
bool                 xcm_mpris_verify_loopback(xcm_mpris_service_t *svc);

// Reveal a file in the desktop file manager via org.freedesktop.FileManager1.ShowItems
bool                 xcm_mpris_show_item_in_file_manager(xcm_mpris_service_t *svc, const char *filepath);

#ifdef __cplusplus
}
#endif

#endif // XCMUSIC_MPRIS_SERVICE_H
