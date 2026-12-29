# The console port (RK3036: two Cortex-A7, Mali-400, OpenGL ES 2, SDL2)

Built with `python3 tools/arm/build.py --rom YOUR_ROM.z64`: `build/arm/dkr_v77.arm` (US 1.0) or `dkr_v80.arm` (US 1.1). Beside it on the console:
`data/` (cut out of your own ROM, never committed), and `dkr.ini` and `README.txt` from `tools/arm/package`.

The static SDL2 it is linked with is built by `tools/arm/build_sdl.sh`.

- `gfx_arm.c` reads the game's display lists on the game's thread and turns them straight into vertices, indices and materials; no N64 chip is imitated.
  The colour combiner is worked out once per material.
- `gpu_draw_arm.c` draws them on a thread of its own: solid things near to far, then what is blended. Triangles that need
  less from a pixel (no fog, a white colour) are drawn apart from those that need more. `gpu_programs.inc` lists the shaders built at the start;
  dkr.log names one that is missing ("built during play").
- `audio_arm.c` does the N64 audio library's commands with NEON, bit for bit as the N64's (`tools/arm/test/audiotest.sh`); `arm_audio.c` plays the result.
- `arm_sys.c`: settings, log, crash report, Home button, the 60 Hz pace. `arm_pads.c`: pads and buttons.txt. `arm_save.c`: the save folder.

`tools/arm/test/run.sh BIN NAME SECONDS` runs one of the test programs below (it says what it needs).

Tests without the console: `tools/arm/test/link_test.py v80 OUT` links the same objects with a made-up SDL (pads from a script, pictures to files), to run
under qemu-arm; with `--ref` it links the software renderer instead, to compare pictures with. `tools/arm/test/bounds.c` reports out-of-bounds indexes
in a build made with clang's `-fsanitize=bounds -fsanitize-minimal-runtime`.
