# Name:        psp.cmake
# Description: the PSP build (pspdev's toolchain): the console game alone, as an EBOOT.PBP
# Version:     0.1.0
# Created:     26-10-2026
# Modified:    26-10-2026
#
# Included by CMakeLists.txt when the toolchain is the PSP's (-DCMAKE_TOOLCHAIN_FILE=$PSPDEV/psp/share/pspdev.cmake).
# The game is the same console build as on a computer, through SDL2 for the PSP, with its picture and controls
# fixed (SEGASONIC_HANDHELD), no EXIT in its menu (the HOME button leaves it), one core (no worker threads) and
# its sprites through the pager (S32_NO_SPRITE_ARRAY: runtime/src/sprite_pager.c), as the PSP has 24 MB for the
# game and the sprite chips alone are 16.
# The assets: segasonic.psp, which tools/make_psp_pack.c writes from segasonic.assets on a computer, goes beside
# EBOOT.PBP, in ms0:/PSP/GAME/SegaSonic/ (the player's own, never shared).

set(SONIC_PSP_OPT_FLAGS
	-O3
	-G0
	-ffast-math
	-fsingle-precision-constant
	-fomit-frame-pointer
	-mno-check-zero-division
	-fno-common)

target_compile_definitions(sonic_game_console PUBLIC SEGASONIC_HANDHELD SEGASONIC_SYSTEM_EXIT)
target_compile_definitions(s32runtime PUBLIC S32_NO_SPRITE_ARRAY)
target_compile_definitions(sonic_data PUBLIC S32_NO_SPRITE_ARRAY)
target_compile_definitions(sonic_game_console PUBLIC S32_NO_SPRITE_ARRAY)

# The Media Engine (ports/psp/me, from the Animal Crossing port): the FM chips' samples are made there
# (ports/psp/psp_fm_me.c) when kcall.prx, a kernel module that lets the game start the ME, is beside EBOOT.PBP
# and the firmware allows it; elsewhere (PPSSPP) the game runs as before.
enable_language(ASM)
set(SONIC_PSP_ME_DIR ${CMAKE_BINARY_DIR}/me)
set(SONIC_PSP_KCALL_EXP ${CMAKE_SOURCE_DIR}/ports/psp/me/kcall_exports.exp)
file(MAKE_DIRECTORY ${SONIC_PSP_ME_DIR})
add_custom_command(OUTPUT ${SONIC_PSP_ME_DIR}/GhuArchKcall.S
	COMMAND ${PSPDEV}/bin/psp-build-exports -s ${SONIC_PSP_KCALL_EXP}
	WORKING_DIRECTORY ${SONIC_PSP_ME_DIR}
	DEPENDS ${SONIC_PSP_KCALL_EXP})
add_custom_command(OUTPUT ${SONIC_PSP_ME_DIR}/kcall_exports.c
	COMMAND ${PSPDEV}/bin/psp-build-exports -b ${SONIC_PSP_KCALL_EXP} > ${SONIC_PSP_ME_DIR}/kcall_exports.c
	DEPENDS ${SONIC_PSP_KCALL_EXP})
# a kernel module: no C library, only the kernel's stubs
add_custom_command(OUTPUT ${SONIC_BIN_DIR}/kcall.prx
	COMMAND ${CMAKE_C_COMPILER} -O2 -G0 -Wall -I${PSPDEV}/psp/sdk/include -D_PSP_FW_VERSION=600 -nostartfiles -nostdlib
		-L${PSPDEV}/psp/sdk/lib -Wl,-q,-T${PSPDEV}/psp/sdk/lib/linkfile.prx -Wl,-zmax-page-size=128
		${CMAKE_SOURCE_DIR}/ports/psp/me/kcall.c ${SONIC_PSP_ME_DIR}/kcall_exports.c
		-lpspmodinfo -lpspkernel -lgcc -o ${SONIC_PSP_ME_DIR}/kcall.elf
	COMMAND ${PSPDEV}/bin/psp-fixup-imports ${SONIC_PSP_ME_DIR}/kcall.elf
	COMMAND ${PSPDEV}/bin/psp-prxgen ${SONIC_PSP_ME_DIR}/kcall.elf ${SONIC_BIN_DIR}/kcall.prx
	DEPENDS ${CMAKE_SOURCE_DIR}/ports/psp/me/kcall.c ${SONIC_PSP_ME_DIR}/kcall_exports.c)
add_custom_target(kcall_prx ALL DEPENDS ${SONIC_BIN_DIR}/kcall.prx)
set_source_files_properties(${SONIC_PSP_ME_DIR}/GhuArchKcall.S PROPERTIES GENERATED TRUE)

add_executable(SegaSonic ports/psp/main.c ports/sdl/settings.c ports/psp/actions.c ports/psp/psp_sdl_shim.c
	ports/psp/psp_fm_me.c ports/psp/me/me.c ports/psp/me/me_handler.S ${SONIC_PSP_ME_DIR}/GhuArchKcall.S)
add_dependencies(SegaSonic kcall_prx)
target_compile_definitions(SegaSonic PRIVATE S32_NO_SPRITE_ARRAY SEGASONIC_HANDHELD)
target_compile_options(s32runtime PRIVATE ${SONIC_PSP_OPT_FLAGS})
target_compile_options(sonic_data PRIVATE ${SONIC_PSP_OPT_FLAGS})
target_compile_options(sonic_game_console PRIVATE ${SONIC_PSP_OPT_FLAGS})
target_compile_options(SegaSonic PRIVATE ${SONIC_PSP_OPT_FLAGS})
set(SONIC_PSP_SDL2_INCLUDE ${CMAKE_SOURCE_DIR}/ports/psp ${CMAKE_SOURCE_DIR}/ports/sdl)
target_include_directories(SegaSonic PRIVATE ${SONIC_PSP_SDL2_INCLUDE})
target_include_directories(sonic_game_console PRIVATE ${SONIC_PSP_SDL2_INCLUDE})
target_link_libraries(SegaSonic PRIVATE sonic_game_console sonic_data m
	pspaudio pspvfpu pspdisplay pspgu pspge psphprm pspctrl psppower psprtc pspsdk)

create_pbp_file(
	TARGET SegaSonic
	ICON_PATH ${CMAKE_SOURCE_DIR}/ports/psp/ICON0.PNG
	BACKGROUND_PATH NULL
	PREVIEW_PATH NULL
	TITLE "SegaSonic The Hedgehog"
	MEMSIZE 1
	BUILD_PRX
	VERSION 01.02)
