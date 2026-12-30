# Diddy Kong Racing for the AGSP console

A native ARM version of *Diddy Kong Racing* (N64, 1997) for the AGSP, an RK3036 retro console (two Cortex-A7 cores at 1.2 GHz, Mali-400 graphics, 32-bit ARM Linux). It is the game's own code compiled for the console, with its own drawing and sound. It is not an emulator.

**Status:** finished, tested on the console, and in the AGSP Game Tool.

The console port is on the [`agsp-arm-port`](https://github.com/jjjwelch/Diddy-Kong-Racing-X-AGSP/tree/agsp-arm-port) branch. The default branch is the project it was made from.

## You need your own ROM

| Version | SHA-1 (`.z64`) |
| --- | --- |
| USA v1.0 | `0cb115d8716dbbc2922fda38e533b9fe63bb9670` |
| USA v1.1 | `6d96743d46f8c0cd0edb0ec5600b003c89b93755` |

No game data is in this repository.

## What it does

* The whole game, for one to four players
* Drawn at 1280x720, with a widescreen mode
* A menu on **Select**: widescreen, frame rate, textures, rumble, button layout, leaving the game
* Progress is kept in a save folder

## Getting it onto the console

The [AGSP Game Tool](https://github.com/jjjwelch/AGSPGameTool) (Windows) makes the finished game folder from your ROM. Copy it to `Games/Native/` on the SD card and start it from the Native Launcher.

## Controls

| Game | Standard / PlayStation pad | The console's own joystick |
| --- | --- | --- |
| A: accelerate, select | A / Cross | A |
| B: brake, reverse, back | X / Square | B |
| Z: use the item | B / Circle, L1 or L2 | Menu (left bumper) |
| R: hop, powerslide | R1 or R2 | Trigger (right bumper) |
| C buttons: camera | right stick, Y / Triangle (up) | |
| Steer | left stick or D-pad | stick |
| The port's menu | Back / Share | Select |

Player 1 is the first pad that is plugged in or paired; the console's own joystick comes after those. Any button can be moved on the
[AGSP Game Tool](https://github.com/jjjwelch/AGSPGameTool)'s Controls tab, which writes a `buttons.txt` next to the game. Hold **Home** (the PS button) for about a second to leave.

## Settings

`dkr.ini` next to the game: `renderheight` (720), `renderwidth`, `audioahead` and more, explained in the [README that comes with the game](https://github.com/jjjwelch/Diddy-Kong-Racing-X-AGSP/blob/agsp-arm-port/tools/arm/package/README.txt).

## How it is put together

Nothing of the N64's chips is imitated: the display lists become vertices and materials directly, a thread of its own draws them, and the N64 audio library's commands are done with NEON, bit for bit as the N64's. [`Platform/arm/README.md`](https://github.com/jjjwelch/Diddy-Kong-Racing-X-AGSP/blob/agsp-arm-port/Platform/arm/README.md) describes the files and the tests.

## Building

```
python3 tools/arm/build.py --rom YOUR_ROM.z64
```

This makes `build/arm/dkr_v77.arm` (US 1.0) or `dkr_v80.arm` (US 1.1). The compiler is `pip install ziglang`; the static SDL2 all these ports use is built by [`build_sdl.sh`](https://github.com/jjjwelch/Diddy-Kong-Racing-X-AGSP/blob/agsp-arm-port/tools/arm/build_sdl.sh).

## Where it comes from

[Diddy-Kong-Racing-X](https://github.com/Team-Resurgent/Diddy-Kong-Racing-X) by Team Resurgent, made from [Bruceleeto's Diddy Kong Racing](https://github.com/Bruceleeto/Diddy-Kong-Racing), the decompilation with its Dreamcast and Linux ports.

The original README, about the Xbox version, is kept as [README.xbox.md](README.xbox.md), and the Dreamcast one as [README.dreamcast.md](README.dreamcast.md).
