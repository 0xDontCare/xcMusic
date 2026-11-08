#ifndef XCMUSIC_MPRIS_SERVICE_H
#define XCMUSIC_MPRIS_SERVICE_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct xcm_mpris_service xcm_mpris_service_t;

xcm_mpris_service_t *xcm_mpris_create(void);
void                 xcm_mpris_poll(xcm_mpris_service_t *svc);
void                 xcm_mpris_destroy(xcm_mpris_service_t *svc);

#ifdef __cplusplus
}
#endif

#endif // XCMUSIC_MPRIS_SERVICE_H
