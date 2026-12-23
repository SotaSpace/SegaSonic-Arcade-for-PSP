# SegaSonic The Hedgehog: PSP port, Source 1.4 Preview (based on the tested 1.3 Preview)

Licence: BSD 3-Clause, as the original port (see LICENSE). No ROM data and no game assets are included: use your own
ROM dump (`rom/`) and extract the assets with `extract_assets.py`, as the original README says.

What this source has
- 1.4 Preview pacing experiment: automatic mode is limited to 60/30 Hz presentation (maximum skip period 2),
  rather than allowing 20/15 Hz. Fixed frame_skip values 3 and 4 remain available for manual testing.
- `ports/psp/`, `ports/sdl2/` (`#ifdef __PSP__`), `CMakeLists.txt` PSP guards: EBOOT/PRX with pspdev (SDL2).
- `runtime/src/sprite_pager.c`, `tools/make_psp_pack.c`: sprite pack `segasonic.psp` (4 KB blocks, LZ4) to fit 24 MB.
  Make it from YOUR assets; do not share it.
- `runtime/src/video.c`: faster layers/mixer/sprites (bit-exact at full resolution, checked by frame hashes), picture
  planning, options `half_lines` (every other line, the text layer stays sharp) and `half_columns` (every other column).
- `runtime/src/ym3438.c`, `sound_chips.c`: FM at full, half, quarter or eighth calculation rate, with linear
  interpolation between calculated samples. The rates are all configurable in `segasonic.ini`.
- Automatic picture pacing starts by attempting one picture per game frame (60 Hz), then measures the real
  workload and increases frame spacing only when needed. In this 1.4 Preview, automatic mode is capped at
  one picture every two game frames (30 Hz); it will not silently fall back to 20 or 15 pictures per second.
  This is a performance experiment, not a guarantee of 30 FPS: if the measured rendering workload is too high,
  the game may still slow down. Compare the log and gameplay against 1.3 before treating this as an improvement.
- Settings in `segasonic.ini`: frame_skip (0 auto, 1-4 fixed picture periods), half_lines, half_columns,
  fm_half_rate, fm_quarter_rate, fm_eighth_rate, volume. When more than one FM reduction is enabled, the
  coarsest enabled rate takes precedence. The default PSP-1000-friendly profile uses half-rate; set all three
  FM flags to `no` for full-rate FM at higher CPU cost.
- Built with -O3 -G0 (faster than -O2 here; -funroll-loops and LTO were not better or did not link).

Build (pspdev toolchain):
    export PSPDEV=/path/to/pspdev PATH=$PSPDEV/bin:$PATH
    cmake -S . -B build/psp -DCMAKE_TOOLCHAIN_FILE=$PSPDEV/psp/share/pspdev.cmake -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS_RELEASE="-O3 -G0"
    cmake --build build/psp --target SegaSonic
Put EBOOT.PBP and segasonic.psp in ms0:/PSP/GAME/SegaSonic/.
