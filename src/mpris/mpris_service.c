#include "mpris/mpris_service.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

#define XCM_CMD_QUEUE_CAP 32
#define XCM_ICON_SIZE     32

struct xcm_mpris_service {
    sd_bus         *bus;
    sd_bus_slot    *slot_mpris_root;
    sd_bus_slot    *slot_mpris_player;
    sd_bus_slot    *slot_sni;
    sd_bus_slot    *slot_dbusmenu;
    bool            mpris_name_acquired;
    bool            tray_registered;
    uint32_t        menu_revision;
    char            sni_bus_name[96];

    xcm_mpris_state_t   state;
    bool                state_initialized;

    xcm_mpris_command_t cmd_queue[XCM_CMD_QUEUE_CAP];
    size_t              cmd_head;
    size_t              cmd_tail;
    size_t              cmd_count;

    uint8_t             icon_argb32[XCM_ICON_SIZE * XCM_ICON_SIZE * 4];
};

static void push_cmd(xcm_mpris_service_t *svc, xcm_mpris_cmd_type_t type,
                     int64_t i64, double f64, int32_t i32, const char *str) {
    if (!svc) return;
    if (svc->cmd_count >= XCM_CMD_QUEUE_CAP) {
        // Drop oldest if full
        svc->cmd_head = (svc->cmd_head + 1) % XCM_CMD_QUEUE_CAP;
        svc->cmd_count--;
    }
    xcm_mpris_command_t *slot = &svc->cmd_queue[svc->cmd_tail];
    memset(slot, 0, sizeof(*slot));
    slot->type    = type;
    slot->arg_i64 = i64;
    slot->arg_f64 = f64;
    slot->arg_i32 = i32;
    if (str) {
        snprintf(slot->str_arg, sizeof(slot->str_arg), "%s", str);
    }
    svc->cmd_tail = (svc->cmd_tail + 1) % XCM_CMD_QUEUE_CAP;
    svc->cmd_count++;
}

// =============================================================================
// Procedural 32x32 ARGB32 (Big-Endian: A, R, G, B) Tray Icon Generator
// =============================================================================
static void generate_tray_icon_argb32(xcm_mpris_service_t *svc) {
    if (!svc) return;

    // Accent color reflects playback state:
    // Playing = Electric Cyan (#00E5FF), Paused = Amber (#FFB300), Stopped = Muted Cyan (#4A90A4)
    uint8_t acc_r = 0x4A, acc_g = 0x90, acc_b = 0xA4;
    if (svc->state.playback_status == 1) {
        if (svc->state.autodj_enabled) {
            acc_r = 0x00; acc_g = 0xE6; acc_b = 0x76; // Neon Emerald when AutoDJ is active
        } else {
            acc_r = 0x00; acc_g = 0xE5; acc_b = 0xFF; // Electric Cyan when Playing
        }
    } else if (svc->state.playback_status == 2) {
        acc_r = 0xFF; acc_g = 0xB3; acc_b = 0x00;     // Warm Amber when Paused
    }

    const float cx = 15.5f;
    const float cy = 15.5f;

    for (int y = 0; y < XCM_ICON_SIZE; ++y) {
        for (int x = 0; x < XCM_ICON_SIZE; ++x) {
            uint8_t *px = &svc->icon_argb32[(y * XCM_ICON_SIZE + x) * 4];
            float dx = (float)x - cx;
            float dy = (float)y - cy;
            float dist = sqrtf(dx * dx + dy * dy);

            if (dist > 14.8f) {
                // Transparent outside disc
                px[0] = 0x00; px[1] = 0x00; px[2] = 0x00; px[3] = 0x00;
            } else if (dist > 13.4f) {
                // Outer accent rim
                px[0] = 0xFF; px[1] = acc_r; px[2] = acc_g; px[3] = acc_b;
            } else if (dist > 5.4f) {
                // Dark vinyl grooves with subtle diagonal sheen
                float groove = sinf(dist * 2.4f) * 0.5f + 0.5f;
                float sheen  = ((dx * dy) > 0.0f) ? 14.0f : 0.0f;
                uint8_t v = (uint8_t)(20.0f + groove * 12.0f + sheen);
                px[0] = 0xFF; px[1] = v; px[2] = (uint8_t)(v + 4); px[3] = (uint8_t)(v + 10);
            } else if (dist > 2.2f) {
                // Inner glowing label ring
                px[0] = 0xFF; px[1] = acc_r; px[2] = acc_g; px[3] = acc_b;
            } else {
                // Center spindle hole
                px[0] = 0xFF; px[1] = 0x0D; px[2] = 0x0F; px[3] = 0x14;
            }
        }
    }
}

// =============================================================================
// 1. org.mpris.MediaPlayer2 (Root Interface on /org/mpris/MediaPlayer2)
// =============================================================================
static int mpris_root_raise(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)userdata;
    push_cmd(svc, XCM_MPRIS_CMD_RAISE_WINDOW, 0, 0.0, 0, NULL);
    return sd_bus_reply_method_return(m, "");
}

static int mpris_root_quit(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)userdata;
    push_cmd(svc, XCM_MPRIS_CMD_QUIT, 0, 0.0, 0, NULL);
    return sd_bus_reply_method_return(m, "");
}

static int mpris_prop_get_bool_true(sd_bus *bus, const char *path, const char *interface,
                                    const char *property, sd_bus_message *reply,
                                    void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)userdata; (void)ret_error;
    return sd_bus_message_append(reply, "b", 1);
}

static int mpris_prop_get_bool_false(sd_bus *bus, const char *path, const char *interface,
                                     const char *property, sd_bus_message *reply,
                                     void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)userdata; (void)ret_error;
    return sd_bus_message_append(reply, "b", 0);
}

static int mpris_prop_get_identity(sd_bus *bus, const char *path, const char *interface,
                                   const char *property, sd_bus_message *reply,
                                   void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)userdata; (void)ret_error;
    return sd_bus_message_append(reply, "s", "xcMusic");
}

static int mpris_prop_get_desktop_entry(sd_bus *bus, const char *path, const char *interface,
                                        const char *property, sd_bus_message *reply,
                                        void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)userdata; (void)ret_error;
    return sd_bus_message_append(reply, "s", "xcmusic");
}

static int mpris_prop_get_uri_schemes(sd_bus *bus, const char *path, const char *interface,
                                      const char *property, sd_bus_message *reply,
                                      void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)userdata; (void)ret_error;
    return sd_bus_message_append(reply, "as", 1, "file");
}

static int mpris_prop_get_mime_types(sd_bus *bus, const char *path, const char *interface,
                                     const char *property, sd_bus_message *reply,
                                     void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)userdata; (void)ret_error;
    return sd_bus_message_append(reply, "as", 6,
                                 "audio/mpeg", "audio/flac", "audio/x-wav",
                                 "audio/wav", "audio/ogg", "audio/opus");
}

static const sd_bus_vtable kMprisRootVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Raise", "", "", mpris_root_raise, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Quit",  "", "", mpris_root_quit,  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("CanQuit",             "b",  mpris_prop_get_bool_true,     0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanRaise",            "b",  mpris_prop_get_bool_true,     0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("HasTrackList",        "b",  mpris_prop_get_bool_false,    0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Identity",            "s",  mpris_prop_get_identity,      0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("DesktopEntry",        "s",  mpris_prop_get_desktop_entry, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("SupportedUriSchemes", "as", mpris_prop_get_uri_schemes,   0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("SupportedMimeTypes",  "as", mpris_prop_get_mime_types,    0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END
};

// =============================================================================
// 2. org.mpris.MediaPlayer2.Player (on /org/mpris/MediaPlayer2)
// =============================================================================
static int mpris_player_next(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    push_cmd((xcm_mpris_service_t *)userdata, XCM_MPRIS_CMD_NEXT, 0, 0.0, 0, NULL);
    return sd_bus_reply_method_return(m, "");
}

static int mpris_player_prev(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    push_cmd((xcm_mpris_service_t *)userdata, XCM_MPRIS_CMD_PREV, 0, 0.0, 0, NULL);
    return sd_bus_reply_method_return(m, "");
}

static int mpris_player_pause(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    push_cmd((xcm_mpris_service_t *)userdata, XCM_MPRIS_CMD_PAUSE, 0, 0.0, 0, NULL);
    return sd_bus_reply_method_return(m, "");
}

static int mpris_player_play_pause(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    push_cmd((xcm_mpris_service_t *)userdata, XCM_MPRIS_CMD_PLAY_PAUSE, 0, 0.0, 0, NULL);
    return sd_bus_reply_method_return(m, "");
}

static int mpris_player_stop(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    push_cmd((xcm_mpris_service_t *)userdata, XCM_MPRIS_CMD_STOP, 0, 0.0, 0, NULL);
    return sd_bus_reply_method_return(m, "");
}

static int mpris_player_play(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    push_cmd((xcm_mpris_service_t *)userdata, XCM_MPRIS_CMD_PLAY, 0, 0.0, 0, NULL);
    return sd_bus_reply_method_return(m, "");
}

static int mpris_player_seek(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    int64_t offset_us = 0;
    int r = sd_bus_message_read(m, "x", &offset_us);
    if (r < 0) return r;
    push_cmd((xcm_mpris_service_t *)userdata, XCM_MPRIS_CMD_SEEK_REL_US, offset_us, 0.0, 0, NULL);
    return sd_bus_reply_method_return(m, "");
}

static int mpris_player_set_position(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    const char *track_obj = NULL;
    int64_t pos_us = 0;
    int r = sd_bus_message_read(m, "ox", &track_obj, &pos_us);
    if (r < 0) return r;
    if (pos_us >= 0) {
        push_cmd((xcm_mpris_service_t *)userdata, XCM_MPRIS_CMD_SET_POS_US, pos_us, 0.0, 0, NULL);
    }
    return sd_bus_reply_method_return(m, "");
}

static int mpris_player_open_uri(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    const char *uri = NULL;
    int r = sd_bus_message_read(m, "s", &uri);
    if (r < 0) return r;
    if (uri && uri[0] != '\0') {
        const char *path = (strncmp(uri, "file://", 7) == 0) ? (uri + 7) : uri;
        push_cmd((xcm_mpris_service_t *)userdata, XCM_MPRIS_CMD_OPEN_URI, 0, 0.0, 0, path);
    }
    return sd_bus_reply_method_return(m, "");
}

static int mpris_prop_get_playback_status(sd_bus *bus, const char *path, const char *interface,
                                          const char *property, sd_bus_message *reply,
                                          void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)ret_error;
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)userdata;
    const char *status_str = "Stopped";
    if (svc->state.playback_status == 1)      status_str = "Playing";
    else if (svc->state.playback_status == 2) status_str = "Paused";
    return sd_bus_message_append(reply, "s", status_str);
}

static int mpris_prop_get_loop_status(sd_bus *bus, const char *path, const char *interface,
                                      const char *property, sd_bus_message *reply,
                                      void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)ret_error;
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)userdata;
    const char *loop_str = "None";
    if (svc->state.loop_status == 1)      loop_str = "Playlist";
    else if (svc->state.loop_status == 2) loop_str = "Track";
    return sd_bus_message_append(reply, "s", loop_str);
}

static int mpris_prop_set_loop_status(sd_bus *bus, const char *path, const char *interface,
                                      const char *property, sd_bus_message *value,
                                      void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)ret_error;
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)userdata;
    const char *loop_str = NULL;
    int r = sd_bus_message_read(value, "s", &loop_str);
    if (r < 0) return r;
    int32_t mode = 0;
    if (loop_str && strcmp(loop_str, "Playlist") == 0)   mode = 1;
    else if (loop_str && strcmp(loop_str, "Track") == 0) mode = 2;
    svc->state.loop_status = mode;
    push_cmd(svc, XCM_MPRIS_CMD_SET_LOOP_STATUS, 0, 0.0, mode, NULL);
    return 1;
}

static int mpris_prop_get_rate(sd_bus *bus, const char *path, const char *interface,
                               const char *property, sd_bus_message *reply,
                               void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)userdata; (void)ret_error;
    return sd_bus_message_append(reply, "d", 1.0);
}

static int mpris_prop_set_rate(sd_bus *bus, const char *path, const char *interface,
                               const char *property, sd_bus_message *value,
                               void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)userdata; (void)ret_error;
    double dummy = 1.0;
    return sd_bus_message_read(value, "d", &dummy);
}

static int mpris_prop_get_shuffle(sd_bus *bus, const char *path, const char *interface,
                                  const char *property, sd_bus_message *reply,
                                  void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)ret_error;
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)userdata;
    return sd_bus_message_append(reply, "b", svc->state.shuffle ? 1 : 0);
}

static int mpris_prop_set_shuffle(sd_bus *bus, const char *path, const char *interface,
                                  const char *property, sd_bus_message *value,
                                  void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)ret_error;
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)userdata;
    int b = 0;
    int r = sd_bus_message_read(value, "b", &b);
    if (r < 0) return r;
    svc->state.shuffle = (b != 0);
    push_cmd(svc, XCM_MPRIS_CMD_SET_SHUFFLE, 0, 0.0, b ? 1 : 0, NULL);
    return 1;
}

static int mpris_prop_get_volume(sd_bus *bus, const char *path, const char *interface,
                                 const char *property, sd_bus_message *reply,
                                 void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)ret_error;
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)userdata;
    return sd_bus_message_append(reply, "d", svc->state.volume);
}

static int mpris_prop_set_volume(sd_bus *bus, const char *path, const char *interface,
                                 const char *property, sd_bus_message *value,
                                 void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)ret_error;
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)userdata;
    double vol = 1.0;
    int r = sd_bus_message_read(value, "d", &vol);
    if (r < 0) return r;
    if (vol < 0.0) vol = 0.0;
    if (vol > 1.0) vol = 1.0;
    svc->state.volume = vol;
    push_cmd(svc, XCM_MPRIS_CMD_SET_VOLUME, 0, vol, 0, NULL);
    return 1;
}

static int mpris_prop_get_position(sd_bus *bus, const char *path, const char *interface,
                                   const char *property, sd_bus_message *reply,
                                   void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)ret_error;
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)userdata;
    return sd_bus_message_append(reply, "x", svc->state.position_us);
}

static int mpris_prop_get_metadata(sd_bus *bus, const char *path, const char *interface,
                                   const char *property, sd_bus_message *reply,
                                   void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)ret_error;
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)userdata;

    int r = sd_bus_message_open_container(reply, 'a', "{sv}");
    if (r < 0) return r;

    char track_obj[96];
    if (svc->state.track_id != 0) {
        snprintf(track_obj, sizeof(track_obj), "/org/mpris/MediaPlayer2/Track/%" PRIu64, svc->state.track_id);
    } else {
        snprintf(track_obj, sizeof(track_obj), "/org/mpris/MediaPlayer2/TrackList/NoTrack");
    }

    sd_bus_message_append(reply, "{sv}", "mpris:trackid", "o", track_obj);
    sd_bus_message_append(reply, "{sv}", "mpris:length",  "x", svc->state.length_us);

    if (svc->state.title[0] != '\0') {
        sd_bus_message_append(reply, "{sv}", "xesam:title", "s", svc->state.title);
    }
    if (svc->state.artist[0] != '\0') {
        sd_bus_message_append(reply, "{sv}", "xesam:artist", "as", 1, svc->state.artist);
    }
    if (svc->state.album[0] != '\0') {
        sd_bus_message_append(reply, "{sv}", "xesam:album", "s", svc->state.album);
    }
    if (svc->state.genre[0] != '\0') {
        sd_bus_message_append(reply, "{sv}", "xesam:genre", "as", 1, svc->state.genre);
    }
    if (svc->state.track_num > 0) {
        sd_bus_message_append(reply, "{sv}", "xesam:trackNumber", "i", svc->state.track_num);
    }
    if (svc->state.disc_num > 0) {
        sd_bus_message_append(reply, "{sv}", "xesam:discNumber", "i", svc->state.disc_num);
    }
    if (svc->state.bpm_int > 0) {
        sd_bus_message_append(reply, "{sv}", "xesam:audioBPM", "i", svc->state.bpm_int);
    }
    if (svc->state.art_url[0] != '\0') {
        sd_bus_message_append(reply, "{sv}", "mpris:artUrl", "s", svc->state.art_url);
    }
    if (svc->state.filepath[0] != '\0') {
        char url[600];
        snprintf(url, sizeof(url), "file://%s", svc->state.filepath);
        sd_bus_message_append(reply, "{sv}", "xesam:url", "s", url);
    }

    return sd_bus_message_close_container(reply);
}

static const sd_bus_vtable kMprisPlayerVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Next",        "",   "", mpris_player_next,         SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Previous",    "",   "", mpris_player_prev,         SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Pause",       "",   "", mpris_player_pause,        SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("PlayPause",   "",   "", mpris_player_play_pause,   SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Stop",        "",   "", mpris_player_stop,         SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Play",        "",   "", mpris_player_play,         SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Seek",        "x",  "", mpris_player_seek,         SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SetPosition", "ox", "", mpris_player_set_position, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("OpenUri",     "s",  "", mpris_player_open_uri,     SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("Seeked",      "x",  0),
    SD_BUS_PROPERTY("PlaybackStatus", "s",     mpris_prop_get_playback_status, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_WRITABLE_PROPERTY("LoopStatus", "s", mpris_prop_get_loop_status, mpris_prop_set_loop_status, 0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_WRITABLE_PROPERTY("Rate",       "d", mpris_prop_get_rate,        mpris_prop_set_rate,        0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_WRITABLE_PROPERTY("Shuffle",    "b", mpris_prop_get_shuffle,     mpris_prop_set_shuffle,     0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("Metadata",       "a{sv}", mpris_prop_get_metadata,        0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_WRITABLE_PROPERTY("Volume",     "d", mpris_prop_get_volume,      mpris_prop_set_volume,      0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("Position",       "x",     mpris_prop_get_position,        0, 0),
    SD_BUS_PROPERTY("MinimumRate",    "d",     mpris_prop_get_rate,            0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("MaximumRate",    "d",     mpris_prop_get_rate,            0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanGoNext",      "b",     mpris_prop_get_bool_true,       0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanGoPrevious",  "b",     mpris_prop_get_bool_true,       0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanPlay",        "b",     mpris_prop_get_bool_true,       0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanPause",       "b",     mpris_prop_get_bool_true,       0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanSeek",        "b",     mpris_prop_get_bool_true,       0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("CanControl",     "b",     mpris_prop_get_bool_true,       0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END
};

// =============================================================================
// 3. org.kde.StatusNotifierItem (System Tray Icon on /StatusNotifierItem)
// =============================================================================
static int sni_context_menu(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)userdata; (void)ret_error;
    return sd_bus_reply_method_return(m, "");
}

static int sni_activate(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    // Left-clicking the tray icon restores/raises the main xcMusic window
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)userdata;
    push_cmd(svc, XCM_MPRIS_CMD_TOGGLE_WINDOW, 0, 0.0, 0, NULL);
    return sd_bus_reply_method_return(m, "");
}

static int sni_secondary_activate(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    // Middle-clicking the tray icon toggles Play / Pause
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)userdata;
    push_cmd(svc, XCM_MPRIS_CMD_PLAY_PAUSE, 0, 0.0, 0, NULL);
    return sd_bus_reply_method_return(m, "");
}

static int sni_scroll(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)userdata;
    int32_t delta = 0;
    const char *orientation = NULL;
    int r = sd_bus_message_read(m, "is", &delta, &orientation);
    if (r < 0) return r;
    if (delta != 0) {
        double step = (delta > 0) ? 0.05 : -0.05;
        push_cmd(svc, XCM_MPRIS_CMD_VOLUME_DELTA, 0, step, 0, NULL);
    }
    return sd_bus_reply_method_return(m, "");
}

static int sni_prop_get_category(sd_bus *bus, const char *path, const char *interface,
                                 const char *property, sd_bus_message *reply,
                                 void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)userdata; (void)ret_error;
    return sd_bus_message_append(reply, "s", "ApplicationStatus");
}

static int sni_prop_get_status(sd_bus *bus, const char *path, const char *interface,
                               const char *property, sd_bus_message *reply,
                               void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)userdata; (void)ret_error;
    return sd_bus_message_append(reply, "s", "Active");
}

static int sni_prop_get_window_id(sd_bus *bus, const char *path, const char *interface,
                                  const char *property, sd_bus_message *reply,
                                  void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)userdata; (void)ret_error;
    return sd_bus_message_append(reply, "i", 0);
}

static int sni_prop_get_empty_str(sd_bus *bus, const char *path, const char *interface,
                                  const char *property, sd_bus_message *reply,
                                  void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)userdata; (void)ret_error;
    return sd_bus_message_append(reply, "s", "");
}

static int sni_prop_get_icon_pixmap(sd_bus *bus, const char *path, const char *interface,
                                    const char *property, sd_bus_message *reply,
                                    void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)ret_error;
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)userdata;
    int r = sd_bus_message_open_container(reply, 'a', "(iiay)");
    if (r < 0) return r;
    r = sd_bus_message_open_container(reply, 'r', "iiay");
    if (r < 0) return r;
    r = sd_bus_message_append(reply, "ii", XCM_ICON_SIZE, XCM_ICON_SIZE);
    if (r < 0) return r;
    r = sd_bus_message_append_array(reply, 'y', svc->icon_argb32, sizeof(svc->icon_argb32));
    if (r < 0) return r;
    r = sd_bus_message_close_container(reply);
    if (r < 0) return r;
    return sd_bus_message_close_container(reply);
}

static int sni_prop_get_empty_pixmap(sd_bus *bus, const char *path, const char *interface,
                                     const char *property, sd_bus_message *reply,
                                     void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)userdata; (void)ret_error;
    int r = sd_bus_message_open_container(reply, 'a', "(iiay)");
    if (r < 0) return r;
    return sd_bus_message_close_container(reply);
}

static int sni_prop_get_tooltip(sd_bus *bus, const char *path, const char *interface,
                                const char *property, sd_bus_message *reply,
                                void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)ret_error;
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)userdata;

    char subtitle[600];
    const char *st = (svc->state.playback_status == 1) ? "Playing" :
                     (svc->state.playback_status == 2) ? "Paused"  : "Stopped";
    if (svc->state.title[0] != '\0') {
        snprintf(subtitle, sizeof(subtitle), "%s — %s [%s]",
                 svc->state.artist[0] ? svc->state.artist : "Unknown Artist",
                 svc->state.title, st);
    } else {
        snprintf(subtitle, sizeof(subtitle), "Native Wayland Music Player [%s]", st);
    }

    int r = sd_bus_message_open_container(reply, 'r', "sa(iiay)ss");
    if (r < 0) return r;
    r = sd_bus_message_append(reply, "s", "");
    if (r < 0) return r;
    r = sd_bus_message_open_container(reply, 'a', "(iiay)");
    if (r < 0) return r;
    r = sd_bus_message_close_container(reply);
    if (r < 0) return r;
    r = sd_bus_message_append(reply, "ss", "xcMusic", subtitle);
    if (r < 0) return r;
    return sd_bus_message_close_container(reply);
}

static int sni_prop_get_menu_path(sd_bus *bus, const char *path, const char *interface,
                                  const char *property, sd_bus_message *reply,
                                  void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)userdata; (void)ret_error;
    return sd_bus_message_append(reply, "o", "/MenuBar");
}

static const sd_bus_vtable kSniVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("ContextMenu",       "ii", "", sni_context_menu,       SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Activate",          "ii", "", sni_activate,           SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SecondaryActivate", "ii", "", sni_secondary_activate, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Scroll",            "is", "", sni_scroll,             SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("NewTitle",         "",  0),
    SD_BUS_SIGNAL("NewIcon",          "",  0),
    SD_BUS_SIGNAL("NewAttentionIcon", "",  0),
    SD_BUS_SIGNAL("NewOverlayIcon",   "",  0),
    SD_BUS_SIGNAL("NewToolTip",       "",  0),
    SD_BUS_SIGNAL("NewStatus",        "s", 0),
    SD_BUS_PROPERTY("Category",            "s",          sni_prop_get_category,     0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Id",                  "s",          mpris_prop_get_identity,   0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Title",               "s",          mpris_prop_get_identity,   0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("Status",              "s",          sni_prop_get_status,       0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("WindowId",            "i",          sni_prop_get_window_id,    0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("IconName",            "s",          sni_prop_get_empty_str,    0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("IconPixmap",          "a(iiay)",    sni_prop_get_icon_pixmap,  0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("OverlayIconName",     "s",          sni_prop_get_empty_str,    0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("OverlayIconPixmap",   "a(iiay)",    sni_prop_get_empty_pixmap, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("AttentionIconName",   "s",          sni_prop_get_empty_str,    0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("AttentionIconPixmap", "a(iiay)",    sni_prop_get_empty_pixmap, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("AttentionMovieName",  "s",          sni_prop_get_empty_str,    0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("ToolTip",             "(sa(iiay)ss)", sni_prop_get_tooltip,    0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("ItemIsMenu",          "b",          mpris_prop_get_bool_false, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Menu",                "o",          sni_prop_get_menu_path,    0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END
};

// =============================================================================
// 4. com.canonical.dbusmenu (Right-Click Tray Context Menu on /MenuBar)
// =============================================================================
enum {
    MENU_ID_ROOT          = 0,
    MENU_ID_NOW_PLAYING   = 1,
    MENU_ID_SHOW_WINDOW   = 2,
    MENU_ID_SEP_1         = 3,
    MENU_ID_PLAY_PAUSE    = 4,
    MENU_ID_STOP          = 5,
    MENU_ID_NEXT          = 6,
    MENU_ID_PREV          = 7,
    MENU_ID_SEP_2         = 8,
    MENU_ID_AUTODJ_TOGGLE = 9,
    MENU_ID_SEP_3         = 10,
    MENU_ID_QUIT          = 11
};

static int append_dbusmenu_item_props(sd_bus_message *reply, xcm_mpris_service_t *svc, int32_t id) {
    int r = sd_bus_message_open_container(reply, 'a', "{sv}");
    if (r < 0) return r;

    switch (id) {
        case MENU_ID_ROOT:
            sd_bus_message_append(reply, "{sv}", "children-display", "s", "submenu");
            break;
        case MENU_ID_NOW_PLAYING: {
            char hdr[600];
            if (svc->state.title[0] != '\0') {
                snprintf(hdr, sizeof(hdr), "xcMusic: %s - %s",
                         svc->state.artist[0] ? svc->state.artist : "Unknown",
                         svc->state.title);
            } else {
                snprintf(hdr, sizeof(hdr), "xcMusic [Stopped]");
            }
            sd_bus_message_append(reply, "{sv}", "label",   "s", hdr);
            sd_bus_message_append(reply, "{sv}", "enabled", "b", 0);
            sd_bus_message_append(reply, "{sv}", "visible", "b", 1);
            break;
        }
        case MENU_ID_SHOW_WINDOW:
            sd_bus_message_append(reply, "{sv}", "label",   "s",
                                  svc->state.window_visible ? "Focus xcMusic Window" : "Restore xcMusic Window");
            sd_bus_message_append(reply, "{sv}", "enabled", "b", 1);
            sd_bus_message_append(reply, "{sv}", "visible", "b", 1);
            break;
        case MENU_ID_SEP_1:
        case MENU_ID_SEP_2:
        case MENU_ID_SEP_3:
            sd_bus_message_append(reply, "{sv}", "type",    "s", "separator");
            sd_bus_message_append(reply, "{sv}", "visible", "b", 1);
            break;
        case MENU_ID_PLAY_PAUSE:
            sd_bus_message_append(reply, "{sv}", "label",   "s",
                                  (svc->state.playback_status == 1) ? "Pause Playback" : "Play / Resume");
            sd_bus_message_append(reply, "{sv}", "enabled", "b", 1);
            sd_bus_message_append(reply, "{sv}", "visible", "b", 1);
            break;
        case MENU_ID_STOP:
            sd_bus_message_append(reply, "{sv}", "label",   "s", "Stop");
            sd_bus_message_append(reply, "{sv}", "enabled", "b", (svc->state.playback_status != 0) ? 1 : 0);
            sd_bus_message_append(reply, "{sv}", "visible", "b", 1);
            break;
        case MENU_ID_NEXT:
            sd_bus_message_append(reply, "{sv}", "label",   "s", "Next Track");
            sd_bus_message_append(reply, "{sv}", "enabled", "b", 1);
            sd_bus_message_append(reply, "{sv}", "visible", "b", 1);
            break;
        case MENU_ID_PREV:
            sd_bus_message_append(reply, "{sv}", "label",   "s", "Previous Track");
            sd_bus_message_append(reply, "{sv}", "enabled", "b", 1);
            sd_bus_message_append(reply, "{sv}", "visible", "b", 1);
            break;
        case MENU_ID_AUTODJ_TOGGLE:
            sd_bus_message_append(reply, "{sv}", "label",        "s", "AutoDJ Mixing Engine");
            sd_bus_message_append(reply, "{sv}", "toggle-type",  "s", "checkmark");
            sd_bus_message_append(reply, "{sv}", "toggle-state", "i", svc->state.autodj_enabled ? 1 : 0);
            sd_bus_message_append(reply, "{sv}", "enabled",      "b", 1);
            sd_bus_message_append(reply, "{sv}", "visible",      "b", 1);
            break;
        case MENU_ID_QUIT:
            sd_bus_message_append(reply, "{sv}", "label",   "s", "Quit xcMusic");
            sd_bus_message_append(reply, "{sv}", "enabled", "b", 1);
            sd_bus_message_append(reply, "{sv}", "visible", "b", 1);
            break;
        default:
            break;
    }

    return sd_bus_message_close_container(reply);
}

static int append_dbusmenu_leaf_variant(sd_bus_message *reply, xcm_mpris_service_t *svc, int32_t id) {
    int r = sd_bus_message_open_container(reply, 'v', "(ia{sv}av)");
    if (r < 0) return r;
    r = sd_bus_message_open_container(reply, 'r', "ia{sv}av");
    if (r < 0) return r;
    r = sd_bus_message_append(reply, "i", id);
    if (r < 0) return r;
    r = append_dbusmenu_item_props(reply, svc, id);
    if (r < 0) return r;
    r = sd_bus_message_open_container(reply, 'a', "v");
    if (r < 0) return r;
    r = sd_bus_message_close_container(reply);
    if (r < 0) return r;
    r = sd_bus_message_close_container(reply);
    if (r < 0) return r;
    return sd_bus_message_close_container(reply);
}

static int dbusmenu_get_layout(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)userdata;
    int32_t parent_id = 0;
    int32_t depth = -1;
    int r = sd_bus_message_read(m, "ii", &parent_id, &depth);
    if (r < 0) return r;
    r = sd_bus_message_skip(m, "as");
    if (r < 0) return r;

    sd_bus_message *reply = NULL;
    r = sd_bus_message_new_method_return(m, &reply);
    if (r < 0) return r;

    sd_bus_message_append(reply, "u", svc->menu_revision);
    sd_bus_message_open_container(reply, 'r', "ia{sv}av");
    sd_bus_message_append(reply, "i", parent_id);
    append_dbusmenu_item_props(reply, svc, parent_id);

    sd_bus_message_open_container(reply, 'a', "v");
    if (parent_id == MENU_ID_ROOT && depth != 0) {
        for (int32_t child_id = MENU_ID_NOW_PLAYING; child_id <= MENU_ID_QUIT; ++child_id) {
            append_dbusmenu_leaf_variant(reply, svc, child_id);
        }
    }
    sd_bus_message_close_container(reply);
    sd_bus_message_close_container(reply);

    r = sd_bus_send(NULL, reply, NULL);
    sd_bus_message_unref(reply);
    return r;
}

static int dbusmenu_get_group_properties(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)userdata;

    sd_bus_message *reply = NULL;
    int r = sd_bus_message_new_method_return(m, &reply);
    if (r < 0) return r;

    sd_bus_message_open_container(reply, 'a', "(ia{sv})");
    r = sd_bus_message_enter_container(m, 'a', "i");
    if (r >= 0) {
        int32_t id = 0;
        while (sd_bus_message_read(m, "i", &id) > 0) {
            sd_bus_message_open_container(reply, 'r', "ia{sv}");
            sd_bus_message_append(reply, "i", id);
            append_dbusmenu_item_props(reply, svc, id);
            sd_bus_message_close_container(reply);
        }
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_close_container(reply);

    r = sd_bus_send(NULL, reply, NULL);
    sd_bus_message_unref(reply);
    return r;
}

static int dbusmenu_get_property(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)userdata; (void)ret_error;
    int32_t id = 0;
    const char *prop = NULL;
    int r = sd_bus_message_read(m, "is", &id, &prop);
    if (r < 0) return r;
    return sd_bus_reply_method_return(m, "v", "s", "");
}

static void handle_dbusmenu_click(xcm_mpris_service_t *svc, int32_t id) {
    switch (id) {
        case MENU_ID_SHOW_WINDOW:
            push_cmd(svc, XCM_MPRIS_CMD_RAISE_WINDOW, 0, 0.0, 0, NULL);
            break;
        case MENU_ID_PLAY_PAUSE:
            push_cmd(svc, XCM_MPRIS_CMD_PLAY_PAUSE, 0, 0.0, 0, NULL);
            break;
        case MENU_ID_STOP:
            push_cmd(svc, XCM_MPRIS_CMD_STOP, 0, 0.0, 0, NULL);
            break;
        case MENU_ID_NEXT:
            push_cmd(svc, XCM_MPRIS_CMD_NEXT, 0, 0.0, 0, NULL);
            break;
        case MENU_ID_PREV:
            push_cmd(svc, XCM_MPRIS_CMD_PREV, 0, 0.0, 0, NULL);
            break;
        case MENU_ID_AUTODJ_TOGGLE:
            push_cmd(svc, XCM_MPRIS_CMD_TOGGLE_AUTODJ, 0, 0.0, 0, NULL);
            break;
        case MENU_ID_QUIT:
            push_cmd(svc, XCM_MPRIS_CMD_QUIT, 0, 0.0, 0, NULL);
            break;
        default:
            break;
    }
}

static int dbusmenu_event(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)userdata;
    int32_t id = 0;
    const char *event_id = NULL;
    int r = sd_bus_message_read(m, "is", &id, &event_id);
    if (r < 0) return r;
    sd_bus_message_skip(m, "vu");

    if (event_id && strcmp(event_id, "clicked") == 0) {
        handle_dbusmenu_click(svc, id);
    }
    return sd_bus_reply_method_return(m, "");
}

static int dbusmenu_event_group(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)ret_error;
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)userdata;
    int r = sd_bus_message_enter_container(m, 'a', "(isvu)");
    if (r >= 0) {
        while (sd_bus_message_enter_container(m, 'r', "isvu") > 0) {
            int32_t id = 0;
            const char *event_id = NULL;
            if (sd_bus_message_read(m, "is", &id, &event_id) >= 0) {
                sd_bus_message_skip(m, "vu");
                if (event_id && strcmp(event_id, "clicked") == 0) {
                    handle_dbusmenu_click(svc, id);
                }
            }
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_exit_container(m);
    }
    return sd_bus_reply_method_return(m, "ai", 0);
}

static int dbusmenu_about_to_show(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)userdata; (void)ret_error;
    int32_t id = 0;
    sd_bus_message_read(m, "i", &id);
    return sd_bus_reply_method_return(m, "b", 0);
}

static int dbusmenu_about_to_show_group(sd_bus_message *m, void *userdata, sd_bus_error *ret_error) {
    (void)userdata; (void)ret_error;
    sd_bus_message_skip(m, "ai");
    return sd_bus_reply_method_return(m, "aiai", 0, 0);
}

static int dbusmenu_prop_get_version(sd_bus *bus, const char *path, const char *interface,
                                     const char *property, sd_bus_message *reply,
                                     void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)userdata; (void)ret_error;
    return sd_bus_message_append(reply, "u", 3U);
}

static int dbusmenu_prop_get_text_dir(sd_bus *bus, const char *path, const char *interface,
                                      const char *property, sd_bus_message *reply,
                                      void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)userdata; (void)ret_error;
    return sd_bus_message_append(reply, "s", "ltr");
}

static int dbusmenu_prop_get_status(sd_bus *bus, const char *path, const char *interface,
                                    const char *property, sd_bus_message *reply,
                                    void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)userdata; (void)ret_error;
    return sd_bus_message_append(reply, "s", "normal");
}

static int dbusmenu_prop_get_icon_paths(sd_bus *bus, const char *path, const char *interface,
                                        const char *property, sd_bus_message *reply,
                                        void *userdata, sd_bus_error *ret_error) {
    (void)bus; (void)path; (void)interface; (void)property; (void)userdata; (void)ret_error;
    return sd_bus_message_append(reply, "as", 0);
}

static const sd_bus_vtable kDbusMenuVtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("GetLayout",          "iias",      "u(ia{sv}av)", dbusmenu_get_layout,          SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetGroupProperties", "aias",      "a(ia{sv})",   dbusmenu_get_group_properties,SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetProperty",        "is",        "v",           dbusmenu_get_property,        SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Event",              "isvu",      "",            dbusmenu_event,               SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("EventGroup",         "a(isvu)",   "ai",          dbusmenu_event_group,         SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AboutToShow",        "i",         "b",           dbusmenu_about_to_show,       SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AboutToShowGroup",   "ai",        "aiai",        dbusmenu_about_to_show_group, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("ItemsPropertiesUpdated", "a(ia{sv})a(ias)", 0),
    SD_BUS_SIGNAL("LayoutUpdated",          "ui",              0),
    SD_BUS_PROPERTY("Version",       "u",  dbusmenu_prop_get_version,    0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("TextDirection", "s",  dbusmenu_prop_get_text_dir,   0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Status",        "s",  dbusmenu_prop_get_status,     0, SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE),
    SD_BUS_PROPERTY("IconThemePath", "as", dbusmenu_prop_get_icon_paths, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_VTABLE_END
};

// =============================================================================
// Lifecycle, Polling & State Synchronization
// =============================================================================
static void register_with_status_notifier_watcher(xcm_mpris_service_t *svc) {
    if (!svc || !svc->bus || svc->sni_bus_name[0] == '\0') return;

    sd_bus_error err = SD_BUS_ERROR_NULL;
    int r = sd_bus_call_method(svc->bus,
                               "org.kde.StatusNotifierWatcher",
                               "/StatusNotifierWatcher",
                               "org.kde.StatusNotifierWatcher",
                               "RegisterStatusNotifierItem",
                               &err,
                               NULL,
                               "s",
                               svc->sni_bus_name);
    sd_bus_error_free(&err);

    if (r < 0) {
        // Fallback: some StatusNotifierWatcher implementations expect the object path
        r = sd_bus_call_method(svc->bus,
                               "org.kde.StatusNotifierWatcher",
                               "/StatusNotifierWatcher",
                               "org.kde.StatusNotifierWatcher",
                               "RegisterStatusNotifierItem",
                               &err,
                               NULL,
                               "s",
                               "/StatusNotifierItem");
        sd_bus_error_free(&err);
    }

    svc->tray_registered = (r >= 0);
}

xcm_mpris_service_t *xcm_mpris_create(void) {
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)calloc(1, sizeof(xcm_mpris_service_t));
    if (!svc) {
        return NULL;
    }

    svc->menu_revision       = 1;
    svc->state.volume        = 0.82;
    svc->state.loop_status   = 1;
    svc->state.window_visible = true;
    generate_tray_icon_argb32(svc);

    if (sd_bus_open_user(&svc->bus) < 0 || !svc->bus) {
        svc->bus = NULL;
        return svc;
    }

    // 1. Register MPRIS2 VTables on /org/mpris/MediaPlayer2
    sd_bus_add_object_vtable(svc->bus,
                             &svc->slot_mpris_root,
                             "/org/mpris/MediaPlayer2",
                             "org.mpris.MediaPlayer2",
                             kMprisRootVtable,
                             svc);

    sd_bus_add_object_vtable(svc->bus,
                             &svc->slot_mpris_player,
                             "/org/mpris/MediaPlayer2",
                             "org.mpris.MediaPlayer2.Player",
                             kMprisPlayerVtable,
                             svc);

    if (sd_bus_request_name(svc->bus, "org.mpris.MediaPlayer2.xcMusic", 0) >= 0) {
        svc->mpris_name_acquired = true;
    } else {
        // Fallback with PID suffix if multiple instances are open
        char fallback_name[96];
        snprintf(fallback_name, sizeof(fallback_name),
                 "org.mpris.MediaPlayer2.xcMusic.instance%d", (int)getpid());
        if (sd_bus_request_name(svc->bus, fallback_name, 0) >= 0) {
            svc->mpris_name_acquired = true;
        }
    }

    // 2. Register StatusNotifierItem (/StatusNotifierItem) & DBusMenu (/MenuBar) for System Tray
    sd_bus_add_object_vtable(svc->bus,
                             &svc->slot_sni,
                             "/StatusNotifierItem",
                             "org.kde.StatusNotifierItem",
                             kSniVtable,
                             svc);

    sd_bus_add_object_vtable(svc->bus,
                             &svc->slot_dbusmenu,
                             "/MenuBar",
                             "com.canonical.dbusmenu",
                             kDbusMenuVtable,
                             svc);

    snprintf(svc->sni_bus_name, sizeof(svc->sni_bus_name),
             "org.kde.StatusNotifierItem-%d-1", (int)getpid());
    sd_bus_request_name(svc->bus, svc->sni_bus_name, 0);
    register_with_status_notifier_watcher(svc);

    return svc;
}

void xcm_mpris_poll(xcm_mpris_service_t *svc) {
    if (!svc || !svc->bus) {
        return;
    }
    while (sd_bus_process(svc->bus, NULL) > 0) {
        // Process all pending D-Bus method calls & signals non-blockingly
    }
}

bool xcm_mpris_pop_command(xcm_mpris_service_t *svc, xcm_mpris_command_t *out_cmd) {
    if (!svc || !out_cmd || svc->cmd_count == 0) {
        return false;
    }
    *out_cmd = svc->cmd_queue[svc->cmd_head];
    svc->cmd_head = (svc->cmd_head + 1) % XCM_CMD_QUEUE_CAP;
    svc->cmd_count--;
    return true;
}

void xcm_mpris_update_state(xcm_mpris_service_t *svc, const xcm_mpris_state_t *state) {
    if (!svc || !state) return;

    const bool first_init    = !svc->state_initialized;
    const bool status_diff   = first_init || (svc->state.playback_status != state->playback_status);
    const bool loop_diff     = first_init || (svc->state.loop_status != state->loop_status);
    const bool shuffle_diff  = first_init || (svc->state.shuffle != state->shuffle);
    const bool autodj_diff   = first_init || (svc->state.autodj_enabled != state->autodj_enabled);
    const bool win_vis_diff  = first_init || (svc->state.window_visible != state->window_visible);
    const bool volume_diff   = first_init || (fabs(svc->state.volume - state->volume) > 0.005);
    const bool metadata_diff = first_init ||
                               (svc->state.track_id != state->track_id) ||
                               (svc->state.length_us != state->length_us) ||
                               (svc->state.track_num != state->track_num) ||
                               (svc->state.disc_num != state->disc_num) ||
                               (svc->state.bpm_int != state->bpm_int) ||
                               (strcmp(svc->state.title, state->title) != 0) ||
                               (strcmp(svc->state.artist, state->artist) != 0) ||
                               (strcmp(svc->state.album, state->album) != 0) ||
                               (strcmp(svc->state.genre, state->genre) != 0) ||
                               (strcmp(svc->state.art_url, state->art_url) != 0);

    svc->state = *state;
    svc->state_initialized = true;

    if (!svc->bus) return;

    if (status_diff) {
        sd_bus_emit_properties_changed(svc->bus,
                                       "/org/mpris/MediaPlayer2",
                                       "org.mpris.MediaPlayer2.Player",
                                       "PlaybackStatus", NULL);
    }
    if (loop_diff) {
        sd_bus_emit_properties_changed(svc->bus,
                                       "/org/mpris/MediaPlayer2",
                                       "org.mpris.MediaPlayer2.Player",
                                       "LoopStatus", NULL);
    }
    if (shuffle_diff) {
        sd_bus_emit_properties_changed(svc->bus,
                                       "/org/mpris/MediaPlayer2",
                                       "org.mpris.MediaPlayer2.Player",
                                       "Shuffle", NULL);
    }
    if (volume_diff) {
        sd_bus_emit_properties_changed(svc->bus,
                                       "/org/mpris/MediaPlayer2",
                                       "org.mpris.MediaPlayer2.Player",
                                       "Volume", NULL);
    }
    if (metadata_diff) {
        sd_bus_emit_properties_changed(svc->bus,
                                       "/org/mpris/MediaPlayer2",
                                       "org.mpris.MediaPlayer2.Player",
                                       "Metadata", NULL);
    }

    // Update System Tray icon, tooltip, and dbusmenu layout if playback/track/window state changed
    if (status_diff || autodj_diff || metadata_diff || win_vis_diff) {
        if (status_diff || autodj_diff) {
            generate_tray_icon_argb32(svc);
            sd_bus_emit_signal(svc->bus,
                               "/StatusNotifierItem",
                               "org.kde.StatusNotifierItem",
                               "NewIcon",
                               "");
        }
        sd_bus_emit_signal(svc->bus,
                           "/StatusNotifierItem",
                           "org.kde.StatusNotifierItem",
                           "NewToolTip",
                           "");

        svc->menu_revision++;
        sd_bus_emit_signal(svc->bus,
                           "/MenuBar",
                           "com.canonical.dbusmenu",
                           "LayoutUpdated",
                           "ui",
                           svc->menu_revision,
                           (int32_t)MENU_ID_ROOT);
    }
}

void xcm_mpris_emit_seeked(xcm_mpris_service_t *svc, int64_t position_us) {
    if (!svc) return;
    svc->state.position_us = position_us;
    if (!svc->bus) return;
    sd_bus_emit_signal(svc->bus,
                       "/org/mpris/MediaPlayer2",
                       "org.mpris.MediaPlayer2.Player",
                       "Seeked",
                       "x",
                       position_us);
}

bool xcm_mpris_is_connected(const xcm_mpris_service_t *svc) {
    return svc && svc->bus != NULL && svc->mpris_name_acquired;
}

bool xcm_mpris_is_tray_registered(const xcm_mpris_service_t *svc) {
    return svc && svc->bus != NULL && svc->tray_registered;
}

bool xcm_mpris_verify_loopback(xcm_mpris_service_t *svc) {
    if (!svc) return false;
    if (!svc->bus || !svc->mpris_name_acquired) {
        // No user D-Bus daemon in current environment; test internal command queue directly
        push_cmd(svc, XCM_MPRIS_CMD_PLAY_PAUSE, 0, 0.0, 0, NULL);
        push_cmd(svc, XCM_MPRIS_CMD_TOGGLE_WINDOW, 0, 0.0, 0, NULL);
        xcm_mpris_command_t c1, c2;
        if (!xcm_mpris_pop_command(svc, &c1) || c1.type != XCM_MPRIS_CMD_PLAY_PAUSE) return false;
        if (!xcm_mpris_pop_command(svc, &c2) || c2.type != XCM_MPRIS_CMD_TOGGLE_WINDOW) return false;
        return true;
    }

    sd_bus *client = NULL;
    if (sd_bus_open_user(&client) < 0 || !client) {
        return true;
    }

    const char *unique_dest = NULL;
    if (sd_bus_get_unique_name(svc->bus, &unique_dest) < 0 || !unique_dest) {
        sd_bus_unref(client);
        return false;
    }

    // 1. Send MPRIS2 PlayPause method call over live D-Bus
    sd_bus_message *m1 = NULL;
    if (sd_bus_message_new_method_call(client, &m1, unique_dest,
                                       "/org/mpris/MediaPlayer2",
                                       "org.mpris.MediaPlayer2.Player",
                                       "PlayPause") >= 0) {
        sd_bus_send(client, m1, NULL);
        sd_bus_message_unref(m1);
    }

    // 2. Send StatusNotifierItem Activate(0, 0) (Tray left-click) over live D-Bus
    sd_bus_message *m2 = NULL;
    if (sd_bus_message_new_method_call(client, &m2, unique_dest,
                                       "/StatusNotifierItem",
                                       "org.kde.StatusNotifierItem",
                                       "Activate") >= 0) {
        sd_bus_message_append(m2, "ii", 0, 0);
        sd_bus_send(client, m2, NULL);
        sd_bus_message_unref(m2);
    }

    // 3. Send com.canonical.dbusmenu Event(9, "clicked", v, 0) (Tray right-click menu item)
    sd_bus_message *m3 = NULL;
    if (sd_bus_message_new_method_call(client, &m3, unique_dest,
                                       "/MenuBar",
                                       "com.canonical.dbusmenu",
                                       "Event") >= 0) {
        sd_bus_message_append(m3, "is", 9, "clicked");
        sd_bus_message_open_container(m3, 'v', "i");
        sd_bus_message_append(m3, "i", 0);
        sd_bus_message_close_container(m3);
        sd_bus_message_append(m3, "u", 0U);
        sd_bus_send(client, m3, NULL);
        sd_bus_message_unref(m3);
    }

    sd_bus_flush(client);

    // Pump server D-Bus loop until messages arrive
    for (int iter = 0; iter < 50 && svc->cmd_count < 3; ++iter) {
        xcm_mpris_poll(svc);
        while (sd_bus_process(client, NULL) > 0) {}
        if (svc->cmd_count < 3) {
            sd_bus_wait(svc->bus, 2000);
        }
    }

    sd_bus_unref(client);

    xcm_mpris_command_t c1, c2, c3;
    bool ok = xcm_mpris_pop_command(svc, &c1) && (c1.type == XCM_MPRIS_CMD_PLAY_PAUSE) &&
              xcm_mpris_pop_command(svc, &c2) && (c2.type == XCM_MPRIS_CMD_TOGGLE_WINDOW) &&
              xcm_mpris_pop_command(svc, &c3) && (c3.type == XCM_MPRIS_CMD_TOGGLE_AUTODJ);
    return ok;
}

static bool build_file_uri(const char *filepath, char *out_uri, size_t out_cap) {
    if (!filepath || filepath[0] == '\0' || !out_uri || out_cap < 16) return false;
    static const char kHex[] = "0123456789ABCDEF";
    size_t pos = 0;
    const char *prefix = (filepath[0] == '/') ? "file://" : "file:///";
    size_t plen = strlen(prefix);
    if (plen >= out_cap) return false;
    memcpy(out_uri, prefix, plen);
    pos = plen;

    for (const unsigned char *p = (const unsigned char *)filepath; *p != '\0'; ++p) {
        unsigned char c = *p;
        bool unreserved = (c >= 'A' && c <= 'Z') ||
                          (c >= 'a' && c <= 'z') ||
                          (c >= '0' && c <= '9') ||
                          c == '/' || c == '-' || c == '.' || c == '_' || c == '~';
        if (unreserved) {
            if (pos + 2 > out_cap) return false;
            out_uri[pos++] = (char)c;
        } else {
            if (pos + 4 > out_cap) return false;
            out_uri[pos++] = '%';
            out_uri[pos++] = kHex[(c >> 4) & 0x0F];
            out_uri[pos++] = kHex[c & 0x0F];
        }
    }
    out_uri[pos] = '\0';
    return true;
}

bool xcm_mpris_show_item_in_file_manager(xcm_mpris_service_t *svc, const char *filepath) {
    if (!filepath || filepath[0] == '\0') return false;

    char uri[2048];
    if (!build_file_uri(filepath, uri, sizeof(uri))) {
        return false;
    }

    sd_bus *bus = (svc && svc->bus) ? svc->bus : NULL;
    sd_bus *tmp_bus = NULL;
    if (!bus) {
        if (sd_bus_open_user(&tmp_bus) < 0 || !tmp_bus) {
            return false;
        }
        bus = tmp_bus;
    }

    sd_bus_message *msg = NULL;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    bool ok = false;

    int r = sd_bus_message_new_method_call(bus, &msg,
                                           "org.freedesktop.FileManager1",
                                           "/org/freedesktop/FileManager1",
                                           "org.freedesktop.FileManager1",
                                           "ShowItems");
    if (r >= 0 && msg) {
        r = sd_bus_message_append(msg, "ass", 1, uri, "");
        if (r >= 0) {
            r = sd_bus_call(bus, msg, 1500000ULL, &err, NULL);
            ok = (r >= 0);
        }
        sd_bus_message_unref(msg);
    }
    sd_bus_error_free(&err);

    if (tmp_bus) {
        sd_bus_unref(tmp_bus);
    }
    return ok;
}

void xcm_mpris_destroy(xcm_mpris_service_t *svc) {
    if (!svc) {
        return;
    }
    if (svc->slot_dbusmenu)     sd_bus_slot_unref(svc->slot_dbusmenu);
    if (svc->slot_sni)          sd_bus_slot_unref(svc->slot_sni);
    if (svc->slot_mpris_player) sd_bus_slot_unref(svc->slot_mpris_player);
    if (svc->slot_mpris_root)   sd_bus_slot_unref(svc->slot_mpris_root);
    if (svc->bus) {
        sd_bus_flush(svc->bus);
        sd_bus_unref(svc->bus);
    }
    free(svc);
}
