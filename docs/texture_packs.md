# Texture packs

The Direct3D 11 renderer made for this game (`PS2_GS=native`) can draw with larger pictures in place of the game's own textures. A pack is
a folder of PNG files. The pictures are game art: make a pack from your own disc, and do not pass it on.

(Packs in PCSX2's format, with `PS2_TEX_PACK`, are another system for the other renderers: [texture_replacement.md](texture_replacement.md).)

## Using a pack

Put the pack, as it is, into the folder `textures` next to the game's data (`data\textures` in a release). Folders inside it are searched too,
so a pack can stay in a folder of its own, and several packs can be there: of two files for the same texture the first by name counts.
Folders whose name starts with `_` are left out, which is a way to switch a part off. The game reads the list of files when it starts.

F1 shows a line **Texture pack** when one was found; it switches between the pack and the game's own textures at once, for comparing.

| Setting | |
| --- | --- |
| `PS2_TEXTURES=<folder>` | another folder; `0` or `off`: no pack |
| `PS2_TEXTURES_MEMORY=<MB>` | main memory for pictures that were read, 2048 |
| `PS2_TEXTURES_VRAM=<MB>` | memory on the graphics card for them, 1024. Less if the card does not give it |
| `PS2_TEXTURES_DUMP=<folder>` | write the textures the game draws with, see below |
| `PS2_ANISO=2..16` | sharper textures on surfaces seen at a flat angle. With a pack it is 8 for the pack's pictures if not set |

Files are read by threads of their own. Until a picture is there the game's own is drawn, so nothing waits. A file that cannot be used
(broken, another shape, smaller than the original) is named in the log, `[textures] ...`, and the game's own texture stays.

Not everything can be replaced. The menus are painted by the game's own program into one picture, which goes to the graphics chip anew when
something changes: they stay as they are. Loading screens, races, racers, craft and the display in races are replaced.

On a weak graphics chip a pack costs speed even at 1x (a processor's own graphics went from 64 to 40 frames a second in the heaviest course,
46 with `PS2_ANISO=2`).

## Sharper without a pack

| Setting | |
| --- | --- |
| `PS2_SCALE=1..6`, `auto` | 5x and 6x are for 4K displays (4K has 4.8 times the game's 448 lines). `auto` measures the card and does not go higher than the display needs, or 4x. It is the default in the game's release |
| a scale above the window | the picture is made smaller with a mean of all its points, which smooths edges: 4x or 6x in a 1080p window is anti-aliasing |
| `PS2_LOD=console` | above 1x, smaller versions of textures come in as early as on the console (blurrier). Without it they come in when the higher resolution needs them. 1x is the same either way |
| `PS2_ANISO=4`, `16` | walls, floors and water seen at a flat angle stay sharp. Not used for the display, menus and letters |

## The files

    <16 hex digits>_<width>x<height>_<format>[_a255].png        for example 005c944b3f4a55d2_256x256_8bit.png

The name says which texture the picture is for: keep it. Only the 16 digits and the size count, what follows is for people.

* **Size**: the original's or up to 16 times that, same shape, at most 8192 on a side. 2x, 4x and 8x are the natural ones; others are
  brought to a whole multiple. The smaller levels for the distance (mipmaps) are made by the game.
* **Alpha** is normal PNG alpha, 255 = opaque. Exception: names with `_a255`. Those textures have values beyond what the PlayStation 2 calls
  opaque (128), so their files hold its own numbers: 128 is opaque and 255 twice that. Keep them as they are.
* Many textures of craft, suits and walls hold their **shine** in alpha: they look see-through in a picture editor and are drawn solid. Do
  not flatten or clean them.
* 8 bits a channel, not interlaced; palette, grey, RGB and RGBA files all work.

`_levels.txt`, if there is one, holds lines `<name of a smaller size> <name of the texture>`. The game draws distant things with smaller
versions of a texture that have names of their own; with the list the large picture serves them too.

### What the name is made of

XXH3 (64 bits) of eight 32-bit numbers `'SDT1', width, height, GS pixel format, 0, 0, 0, 0` and then all texels of the largest level, row by
row, as R, G, B, A bytes with the palette applied and alpha as the PlayStation 2 has it. So the name does not depend on the resolution, the
graphics card, the place in memory or the order of the palette; a texture used with two palettes has two names, one for each colouring.

## Getting the textures

All of them, from the disc (17 seconds, no game needed; Python 3 without any packages):

    python scripts/textures_from_disc.py game.iso dump

This also writes `_where.txt` (the names of the game's own files each texture is from) and `_levels.txt`.

Or those the game draws with while you play: `PS2_TEXTURES_DUMP=<folder>`. Each is written once; a second run adds to the folder.
Not written, and never replaced:

* what the game draws itself and then uses as a texture: reflections, the blur, the screens inside the picture;
* films, and pictures made anew each frame: a texture without a palette has to be there for 8 frames;

`_left_out.txt` lists these with the reason. Button pictures (docs/controller_input.md) are drawn by the program and change with the
controller; those of the pack are used only where the game's own would be seen.

## Making a pack

With Real-ESRGAN (`realesrgan-ncnn-vulkan`, to be had from its authors):

    python scripts/make_texture_pack.py dump pack --upscaler path/to/realesrgan-ncnn-vulkan.exe

The script works with four processes at the lowest priority so that the PC stays cool and usable (`--jobs 8` is faster and hotter); the 2949
textures take from ten minutes to half an hour, depending on the card and the processor. `--plain` instead of `--upscaler` makes a sharpened enlargement without any other program; `--tint` marks
every texture, to see which ones are replaced. What the script takes care of (colour apart from alpha, borders for textures that repeat, what
it leaves alone) is described at its top. `_pack.txt` in the pack says for each texture what was done. Files that are already in the pack
stay, so pictures you painted yourself are safe; `--again` makes all of them anew.

To change a single texture, find it by its name in `_where.txt` or by looking through the dump, paint it at 2x to 8x the size and put it into
the pack under the same name.
