#ifndef LIBXMP_TIMED_H
#define LIBXMP_TIMED_H

#include "common.h"

/* Detach and free the frame-scheduled timed player state attached to the
 * context, if one is active.  This clears the pending event queue and the
 * sample position; it is invoked by the normal player teardown paths. */
void libxmp_timed_detach(struct context_data *ctx);

#endif /* LIBXMP_TIMED_H */
