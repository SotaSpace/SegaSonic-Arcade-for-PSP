#ifndef PSP_ME_H
#define PSP_ME_H

#include <stdbool.h>
#include <stdint.h>

/* The Media Engine, the second Allegrex of the PSP, running code of our own. It shares the main
 * memory but has caches of its own: data both sides read goes through uncached addresses
 * (ME_UNCACHED) or is written back from the cache of the side that wrote it. Code that runs on
 * the ME makes no system calls. */

#define ME_UNCACHED(p) ((void *)(0x40000000 | (uintptr_t)(p)))

typedef void (*MeEntry)(void);

/* Loads the kernel bridge (kcall.prx, in modules_dir) and takes over the sleep and wake events of
 * the ME. False where that is not allowed, or where there is no real ME (PPSSPP); the ME is then
 * simply not used. */
bool me_init(const char *modules_dir);
/* Resets the ME and starts it at `entry`, which must never return. */
bool me_start(MeEntry entry);
/* Holds the ME in reset. Park it first: a reset in the middle of a memory access hangs the PSP. */
void me_stop(void);
/* The app ends: the ME stopped and the app's sleep and wake handler taken out of kcall.prx. */
void me_shutdown(void);

/* On the ME: its whole data cache written back and dropped. */
void me_dcache_writeback_invalidate_all(void);

#endif
