/* Kernel bridge: runs a function of the app with kernel privileges, which starting and stopping
 * the Media Engine needs (its reset vector and registers are kernel only). From GhuArch
 * (src/me/kcall.c).
 *
 * The approach (a tiny kernel module that calls back into the app) follows the Media Engine
 * work of mcidclan (m-c/d), psp-media-engine-custom-core, MIT License, Copyright (c) 2026
 * mcidclan: https://github.com/mcidclan/psp-media-engine-custom-core */
#include <pspkernel.h>
#include <psputilsforkernel.h>
#include <pspsysevent.h>

PSP_MODULE_INFO("GhuArchKcall", 0x1006, 1, 0);
PSP_NO_CREATE_MAIN_THREAD();

typedef int (*KcallFn)(void *arg);

/* Runs fn (a function of the app) in kernel mode, through its cached kernel address. */
int ghu_kcall(KcallFn fn, void *arg) {
    sceKernelIcacheInvalidateAll();
    KcallFn kernel_fn = (KcallFn)(0x80000000 | (unsigned int)fn);
    return kernel_fn(arg);
}

/* The handler of the app (me.c) while it runs, NULL once it is gone. The firmware keeps calling
 * the handler it was given until the next LoadExec, so that one lives here, in the kernel module,
 * and never points into the app after the app has ended. */
static PspSysEventHandlerFunc app_events;
static int installed;

static int me_events(int id, char *name, void *param, int *result) {
    PspSysEventHandlerFunc fn = app_events;
    return fn ? fn(id, name, param, result) : 0;
}

/* Replaces the handler of the system events of the Media Engine RPC of the firmware (sleep and
 * wake), which would otherwise try to talk to the firmware's code on the ME while ours runs.
 * `handler` is the app's (NULL when the app ends). */
int ghu_kcall_me_events(void *handler) {
    app_events = (PspSysEventHandlerFunc)handler;
    if (installed) return 0;
    PspSysEventHandler *seh = sceKernelReferSysEventHandler();
    /* PPSSPP has no such function: an unresolved import returns an error code, not a list. */
    if (((unsigned int)seh & 0x1FFFFFFF) < 0x08000000 || ((unsigned int)seh & 0x1FFFFFFF) >= 0x0C000000) return -1;
    while (seh) {
        if (seh->name && seh->name[3] == 'M' && seh->name[4] == 'e' && seh->name[5] == 'R') {
            seh->handler = me_events;
            installed = 1;
            return 0;
        }
        seh = seh->next;
    }
    return -1;
}

int module_start(SceSize args, void *argp) { (void)args; (void)argp; return 0; }
int module_stop(void) { return 0; }
