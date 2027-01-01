#ifndef UPDATE_GUARD_H_
#define UPDATE_GUARD_H_

#include <stdbool.h>

typedef struct GlobalState GlobalState;

/* A new version has to prove itself: it must run for 10 minutes with the chip delivering
 * results. If it crashes three times before that, the previous version starts again.
 * Once proven, only the factory slot and the running version are kept. */

/* Call right before the new slot is made the one to start. */
void update_guard_begin(void);
void update_guard_cancel(void);
/* Call once early at start, after the settings storage is ready. May restart the miner. */
void update_guard_check_boot(void);
/* Call about once a second. */
void update_guard_tick(GlobalState *gs);
bool update_guard_is_pending(void);
/* Seconds until the other slots are cleared, 0 when that is done. */
int update_guard_seconds_left(void);

#endif /* UPDATE_GUARD_H_ */
