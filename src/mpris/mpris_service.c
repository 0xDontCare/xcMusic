#include "mpris/mpris_service.h"

#include <stdlib.h>
#include <systemd/sd-bus.h>

struct xcm_mpris_service {
    sd_bus *bus;
};

xcm_mpris_service_t *xcm_mpris_create(void) {
    xcm_mpris_service_t *svc = (xcm_mpris_service_t *)calloc(1, sizeof(xcm_mpris_service_t));
    if (!svc) {
        return NULL;
    }
    if (sd_bus_open_user(&svc->bus) < 0) {
        svc->bus = NULL;
    }
    return svc;
}

void xcm_mpris_poll(xcm_mpris_service_t *svc) {
    if (!svc || !svc->bus) {
        return;
    }
    while (sd_bus_process(svc->bus, NULL) > 0) {
        // Process pending D-Bus messages non-blockingly
    }
}

void xcm_mpris_destroy(xcm_mpris_service_t *svc) {
    if (!svc) {
        return;
    }
    if (svc->bus) {
        sd_bus_unref(svc->bus);
    }
    free(svc);
}
