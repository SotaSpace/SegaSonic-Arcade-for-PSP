/* Starting and stopping the Media Engine with code of our own. From GhuArch (src/me/me.c).
 *
 * The method (reset vector at 0xbfc00000, reset line in 0xbc10004c, kernel bridge, the
 * clock setup and cache handling on the ME side) follows the Media Engine work of mcidclan
 * (m-c/d), psp-media-engine-custom-core, MIT License, Copyright (c) 2026 mcidclan:
 * https://github.com/mcidclan/psp-media-engine-custom-core */
#include "me.h"
#include <pspkernel.h>
#include <pspsdk.h>
#include <stdio.h>
#include <string.h>

/* The kernel bridge (kcall.c). */
int ghu_kcall(int (*fn)(void *), void *arg);
int ghu_kcall_me_events(void *handler);

extern char ghu_me_handler_start[], ghu_me_handler_end[], ghu_me_handler_boot[];

#define HW(addr) (*(volatile uint32_t *)(addr))
#define ME_RESET_VECTOR 0xbfc00000
#define SYS_RESET_ENABLE 0xbc10004c
#define ME_RESET_BITS 0x14

static bool available, running;
/* The function the ME runs, read by ghu_me_boot (uncached: written by the main CPU). */
static volatile MeEntry me_entry_raw[16] __attribute__((aligned(64)));
#define me_entry (*(volatile MeEntry *)ME_UNCACHED(&me_entry_raw[0]))

/* ---------------------------------------------------------------- ME side */

void me_dcache_writeback_invalidate_all(void) {
    __asm__ volatile("sync");
    for (uint32_t i = 0; i < 8192; i += 64) {
        __asm__ volatile("cache 0x14, 0(%0)" :: "r"(i));
        __asm__ volatile("cache 0x14, 0(%0)" :: "r"(i));
    }
    __asm__ volatile("sync");
}

static void me_icache_invalidate_all(void) {
    __asm__ volatile("sync");
    for (uint32_t i = 0; i < 8192; i += 64) {
        __asm__ volatile("cache 0x04, 0(%0)" :: "r"(i));
        __asm__ volatile("cache 0x04, 0(%0)" :: "r"(i));
    }
    __asm__ volatile("sync");
}

/* Where the reset handler jumps, on the ME: clean caches (they may hold lines of the firmware's
 * ME code), the clock dividers of the ME at full speed, then the work. */
__attribute__((noinline, aligned(4))) void ghu_me_boot(void) {
    me_dcache_writeback_invalidate_all();
    me_icache_invalidate_all();
    HW(0xbc200000) = 511 << 16 | 511;
    HW(0xbc200004) = 511 << 16 | 511;
    HW(0xbc200008) = 511 << 16 | 511;
    __asm__ volatile("sync");
    MeEntry entry = me_entry;
    if (entry) ((MeEntry)(0x80000000 | (uint32_t)entry))();
    for (;;) __asm__ volatile("nop; nop; nop; nop; nop; nop; nop; sync");
}

/* ------------------------------------------------------------- main side */

static int kernel_start(void *arg) {
    (void)arg;
    uint32_t size = (uint32_t)(ghu_me_handler_end - ghu_me_handler_start);
    HW(SYS_RESET_ENABLE) = ME_RESET_BITS;  /* hold the ME while its vector is rewritten */
    __asm__ volatile("sync");
    memcpy((void *)ME_RESET_VECTOR, ghu_me_handler_start, size);
    HW(ME_RESET_VECTOR + (uint32_t)(ghu_me_handler_boot - ghu_me_handler_start)) = (uint32_t)ghu_me_boot;
    sceKernelDcacheWritebackInvalidateAll();
    sceKernelIcacheInvalidateAll();
    HW(SYS_RESET_ENABLE) = ME_RESET_BITS;
    HW(SYS_RESET_ENABLE) = 0;
    __asm__ volatile("sync");
    return 0;
}

static int kernel_stop(void *arg) {
    (void)arg;
    HW(SYS_RESET_ENABLE) = ME_RESET_BITS;
    __asm__ volatile("sync");
    return 0;
}

/* The firmware tells the ME RPC about sleep and wake: the ME stops before the PSP sleeps and
 * starts again (at the same entry) when it wakes. Runs in kernel mode. */
static int me_events(int id, char *name, void *param, int *result) {
    (void)name; (void)param; (void)result;
    if (!running) return 0;
    if (id == 0x00000402) kernel_stop(NULL);
    else if (id == 0x00010005) kernel_start(NULL);
    return 0;
}

bool me_init(const char *modules_dir) {
    if (available) return true;
    char path[320];
    snprintf(path, sizeof(path), "%s/kcall.prx", modules_dir);
    if (pspSdkLoadStartModule(path, PSP_MEMORY_PARTITION_KERNEL) < 0) return false;
    if (ghu_kcall_me_events((void *)me_events) < 0) return false;
    available = true;
    return true;
}

bool me_start(MeEntry entry) {
    if (!available) return false;
    me_entry = entry;
    sceKernelDcacheWritebackInvalidateAll();
    ghu_kcall(kernel_start, NULL);
    running = true;
    return true;
}

void me_stop(void) {
    if (!available || !running) return;
    ghu_kcall(kernel_stop, NULL);
    running = false;
}

void me_shutdown(void) {
    me_stop();
    if (available) ghu_kcall_me_events(NULL);  /* the handler of kcall.prx outlives the app */
}
