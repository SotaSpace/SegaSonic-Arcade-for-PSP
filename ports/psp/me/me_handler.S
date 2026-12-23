/* The first code the Media Engine runs after its reset: copied by me.c to 0xbfc00000, the */
/* reset vector of the ME. It opens the buses and the memory to the ME, picks the top of its */
/* local memory for the stack and jumps to ghu_me_boot (me.c) in main memory. */

/* The sequence follows meLibHandler of mcidclan (m-c/d), psp-media-engine-custom-core, */
/* MIT License, Copyright (c) 2026 mcidclan: */
/* https://github.com/mcidclan/psp-media-engine-custom-core */

    .set noreorder
    .set noat
    .text
    .align 4
    .global ghu_me_handler_start
    .global ghu_me_handler_end
    .global ghu_me_handler_boot

ghu_me_handler_start:
    lui     $k0, 0xbc10
    li      $k1, 0x0f
    sw      $k1, 0x50($k0)  /* bus clock enable */
    lw      $k1, 0x40($k0)
    ori     $k1, $k1, 0x02
    sw      $k1, 0x40($k0)  /* tachyon configuration */
    li      $k1, -1
    sw      $k1, 0x04($k0)  /* clear the NMI flags */
    sync

    lui     $k0, 0xbc00  /* lift the memory and register protections (0xbc000000-0xbc000044) */
    li      $k1, -1
    sw      $k1, 0x00($k0)
    sw      $k1, 0x04($k0)
    sw      $k1, 0x08($k0)
    sw      $k1, 0x0c($k0)
    sw      $k1, 0x10($k0)
    sw      $k1, 0x14($k0)
    sw      $k1, 0x18($k0)
    sw      $k1, 0x1c($k0)
    sw      $k1, 0x20($k0)
    sw      $k1, 0x24($k0)
    sw      $k1, 0x28($k0)
    sw      $k1, 0x2c($k0)
    sw      $k1, 0x30($k0)
    sw      $k1, 0x34($k0)
    sw      $k1, 0x38($k0)
    sw      $k1, 0x3c($k0)
    sw      $k1, 0x40($k0)
    sw      $k1, 0x44($k0)
    sync

    li      $k0, 0x30000000  /* kernel mode, FPU on, interrupts off */
    mtc0    $k0, $12
    sync

    lui     $k0, 0x8830  /* the stack at the top of the local memory: 4 MB on the models */
    lw      $k1, 0x18($k0)  /* whose ME image has this word, 2 MB before */
    lui     $k0, 0x279c
    ori     $k0, $k0, 0x637c
    bne     $k0, $k1, 1f
    lui     $sp, 0x8020
    lui     $sp, 0x8040
1:
    lui     $k0, 0xbfc0  /* the address of ghu_me_boot, written below by me.c */
    lw      $k0, 0x100($k0)
    nop
    lui     $k1, 0x8000
    or      $k0, $k0, $k1  /* through the cached kernel segment */
    cache   0x8, 0($k0)
    sync
    jr      $k0
    nop

    .org    0x100  /* the boot address at a fixed place, read above */
ghu_me_handler_boot:
    .word   0
ghu_me_handler_end:
