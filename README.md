# Splashdown: Rides Gone Wild, PC recompilation (work in progress)

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

An unofficial static recompilation of *Splashdown: Rides Gone Wild* (PS2, 2003, USA version SLUS-20686) for Windows.
**You give it the ISO of your own disc, and it builds the PC game from it**: the game's PS2 code is translated to C++
and compiled for x86-64, and the PS2 hardware around it is replaced by PC code one layer at a time: renderer, sound,
files, controller, saving.

**This repository contains no game code and no game data.** The release download is the ready-built program: it has the
translated code of the game in it, but no file of the disc. Both need your own disc image to play.

![Port progress](assets/sd2-progress.svg)

**It is not finished.** The percentage counts how many of the PS2's parts have been replaced and how much of the game
has been played and checked. It is a count of parts, not of the hours of work left: the parts that remain are the hard
ones.

## Where each part stands

<!-- progress:start -->
| Part | Done | | Where it stands |
|---|---:|---|---|
| Game code | 100% | `██████████` | The main processor's code is translated to C++ and compiled for x86-64. Nothing is interpreted. |
| File loading | 100% | `██████████` | Game data loads from a plain folder through PC code (1506 reads in a boot-to-race run). |
| Controller | 100% | `██████████` | PC code answers the game's pad calls. Rumble only tried with a virtual controller. |
| Saving | 100% | `██████████` | Saves are plain files in a folder. Format, save, overwrite and reload tested. Old memory card files can be imported. |
| Second processor (IOP) | 100% | `██████████` | None of the game's six PS2 modules are loaded. The emulated IOP runs 0 cycles of module code; it only passes sound output on. |
| Sound | 99% | `██████████` | Own sound engine with the chip's echo. Fed the same commands at the same times as the game's own driver, it gives the same samples in nine recorded scenes (races, crashes, pause, results, menus). Played live, a volume ramp can land about a millisecond early or late. The game itself never makes the echo audible (a bug on the disc reads its strength as 0, and the port keeps that). Nobody has listened to it yet. |
| Renderer | 98% | `██████████` | Direct3D 11 renderer made for this game, 1x to 6x resolution (PS2_SCALE=auto measures the card), 60 fps. At 1x, 75 of 78 captures over all kinds of scenes match the exact software renderer byte for byte on an NVIDIA card and an integrated AMD chip; the other three differ by 1 to 9 pixels in a helper buffer. At 2x to 4x no pixel inside the picture differs. No vendor-specific driver calls; a lost graphics device is recovered. It still takes PS2-style draw commands. The integrated AMD chip tried reaches 56 to 60 fps at 1x on most courses and 45 to 52 on three. Intel cards are untested. |
| Vertex programs (VU1) | 95% | `██████████` | All 53 of the game's modules run as PC code (C++ with AVX2); in 176 saved scenes no program start fell back to translated code. 0 differences against the PS2 code in about 150 million compared calls over boot, menus, 47 race starts, Versus, Training and the Warehouse, and in whole 3-lap races. 16 of the modules never started in the game and are only checked with made-up input. They run on the processor, not as GPU shaders. |
| Films | 99% | `██████████` | Own film player: every picture of all 18 films matches the game's player, started from their real places in the game (boot, attract, Options > Videos, Credits, the winner's films), and the sound matches except about a hundred samples at the end of two films. Skipping and film end leave the game in the same state. Not yet watched by a person. |
| Played and checked | 80% | `████████░░` | By scripted runs: all 28 training lessons passed, a World Rookie career raced honestly against rivals that really race (2nd overall, pieced together over save states), 6 honest single-race wins on four courses, all six careers to their final standings, ending film and credits with the rivals held still by a test switch, 100% unlocked with the game's own cheat code and all 12 racers' films, timed freestyle, time trial, stunt practice, Versus race and freestyle to results, all 12 racers, 6 suits and every watercraft, every option, saves in every failure case, and one hour without a restart at 59.2 fps with no gap in the sound. No crash or hang. Not done: a career won 1st overall without the test switch, honest wins on the other 15 courses, and nobody has played it by hand yet, with a real controller and speakers. |
| **Total** | **97%** | `██████████` | Plain average of the rows above. |
<!-- progress:end -->

The numbers come from [`port/splashdown2/progress.json`](port/splashdown2/progress.json);
`python scripts/sd2_progress.py` redraws the bar and this table.

## What works today

- The whole game: Arcade, Career, Training, Versus in split screen, at 60 fps, 16:9, at three times the PS2's resolution by default and up to 6x (above 4K).
- Button prompts follow the connected controller: A/B/X/Y with an Xbox pad, the PlayStation symbols otherwise.
- Texture packs: PNGs in the `textures` folder of the game's data replace the game's textures ([docs/texture_packs.md](docs/texture_packs.md) tells how to make one from your own disc). No pack is included.
- Sound, films, file loading, controller input and saving all run as PC code; the PS2's second processor has nothing left to do.
- Two renderers: the Direct3D 11 one written for this game (`PS2_GS=native`) and PCSX2's (`PS2_GS=pcsx2`) as a fallback.

## What does not

- The 53 vertex program modules are PC code that runs on the processor, not GPU shaders. 16 of them never started in any scene tried and are only checked with made-up input.
- Nobody has played the port through by hand yet. Scripted runs cover every Arcade course, Training, Career to the credits and Versus; see the table for what they leave out.
- Windows only so far. Only the US disc (SLUS-20686) is supported.

## Installing it with RecompLauncher

The release download works with [RecompLauncher](https://recomplauncher.com): pick your own disc image of the USA version
(SLUS-20686, `.iso` or `.chd`), press Set Up, then Play. The setup checks the image and keeps it with the game, which takes
seconds and, on the same drive, no extra space. The resolution, the window, the button prompts, the texture filtering and the renderer can be set on the game's page. Saves,
`keys.ini`, logs and caches are in the data folder the launcher gives the game.

Without the launcher: unpack the zip, drop your disc image onto `Splashdown.exe`, and start `Splashdown.exe` from then on; saves and
settings are in the folder `data` next to it. You need Windows 10 or 11 and a processor with AVX2. The release is a Windows program;
Linux and the Steam Deck (Proton) are untested.

## Building it yourself from your disc

You need Windows 10 or 11, [Git for Windows](https://git-scm.com/download/win), about 6 GB of free space, and an ISO
of your own US disc.

1. Download this repository (green **Code** button, *Download ZIP*, and extract it; or `git clone`).
2. Drag your ISO onto **`Build Splashdown.cmd`**.
3. When it says *Done*, start **`Play Splashdown.cmd`**.

The build downloads its compiler and tools the first time (about 350 MB, 1.2 GB unpacked, into the `tools` and
`third_party` folders, nothing is installed on the PC), checks that the image is the right disc, translates the game and
compiles the result. That took 3 minutes on an 8-core PC (Ryzen 7 9800X3D), downloads included; older PCs need longer.
With `--tour` the game also plays by itself for about half an hour, to find and compile the vector programs of the
courses: only useful for running with the native VU1 code off (`PS2_VU1_NATIVE=0`). From Git Bash it is one line:

```sh
bash scripts/splashdown.sh /path/to/your/disc.iso
```

The game keeps reading films and music from your disc image, so keep the ISO where it is (or the copy in
`games/splashdown2`). Saves are plain files in `games/splashdown2/saves`.

The game-specific code is in [`port/splashdown2/`](port/splashdown2). The switch `PS2_NATIVE` turns the native parts
on and off by group (`files`, `pad`, `sound`, `card`, `film`); `PS2_GS=pcsx2` picks the other renderer and `PS2_SCALE=1..6`
the resolution. More about the tool underneath: [README-ps2-native-recomp.md](README-ps2-native-recomp.md).

## Credits and licence

Built on [ps2-native-recomp](https://github.com/exoteric33/ps2-native-recomp) by exoteric33 (GPL-3.0), which builds on
[ps2-web-recomp](https://github.com/snuri00/ps2-web-recomp) by Samir Nuri (MIT), and uses PCSX2's renderer. Its original
README is kept as [README-ps2-native-recomp.md](README-ps2-native-recomp.md). This port is GPL-3.0 as well; see
[LICENSE](LICENSE) and [NOTICE.txt](NOTICE.txt).

*Splashdown* is a trademark of its owners. This project is not affiliated with or endorsed by them, and it ships none of
their code, art or sound.
