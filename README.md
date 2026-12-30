# XenonHearth

Magic Knight Rayearth (Sega Saturn, USA) as an Xbox Live Arcade-style title for the Xbox 360.
The game's SH-2 code is recompiled ahead of time to native PowerPC code; the rest of the Saturn
(VDP1, VDP2, SCSP, 68000, CD block) runs from FireHearth's machine code, ported to
the 360 and spread over its hardware threads. An unofficial fan project; it contains nothing of the
game until you prepare it with your own disc.

## Play

Get `XenonHearth-<version>.zip` from Releases, extract it and open `XenonHearth Setup.exe` on a Windows PC.
Give it the .cue of your own Magic Knight Rayearth (USA) disc and choose how to install:

- **Content Folder**: an Xbox Live Arcade package. Install to a USB drive, or copy the `Content` folder to the
  root of the console's hard disk. The game appears under Arcade.
- **Plain XEX**: a `Magic Knight Rayearth` folder with `default.xex`, for launchers like Aurora.

It needs a console that runs unsigned code.

| Saturn layout (default) | Face-button layout | Game |
|---|---|---|
| D-pad, left stick | same | move |
| START | START | pause, game menu |
| A | X | attack, talk (Saturn A) |
| B | A | jump (Saturn B) |
| RB | B | cast magic (Saturn C) |
| X | RT | dash (Saturn X) |
| Y | Y | map (Saturn Y) |
| LB | LT | select magic (Saturn Z) |
| LT / RT | LB / RB | switch knight (Saturn L / R) |
| BACK | BACK | XenonHearth's menu |

Saves are the game's own: START, then the diary (Illustrated Diary Writing). There is room for six. They live in your profile's saved game.
On a 4:3 display (console set to Standard) the picture fills the screen and the menus use a 4:3 layout.

Hold the left stick in and press the right stick for timings, averaged over half a second. Machine (the
game itself), sound, sprites and picture each have hardware threads of their own and are at full speed
at 16.7 ms or less. "Waits" is the part of machine spent waiting for the other two; "audio" is how
many frames of sound are queued (4 or 5 is healthy). The second line shows the stage, the knights'
weapon levels and spells, and the achievements earned, written to the profile, and any error.

## Build

Visual Studio with RXDK-360 (clang toolset) and Python 3.

1. `python tools\prepare_disc.py "C:\path\to\Magic Knight Rayearth (USA).cue"`: recompiles the game
   and its sound effect program into `gen\` and puts the disc in `media\disc\`. Once. Expects FireHearth in `..\FireHearth`
   (or give its path second).
2. `python tools\fix_sdk_libs.py`: once, see below.
3. Open `XenonHearth.sln`, choose Release, build. Output: `build\Release\`.
4. `python tools\make_package.py`: makes `package\Content\...`. The ESRB picture for the Blades game
   information page is taken from an XBLA package you own (`..\ContentBase`, or `--base FILE`).
   `--check FILE` lists and verifies a package.
5. `python tools\make_setup.py`: makes the installer for players and its ZIP in `dist\`. It needs no extra tools:
   it uses the C# compiler that comes with Windows. The installer holds `default.xex` but nothing from
   `media\disc\`, and makes the same package as step 4. Without a window:
   `"XenonHearth Setup.exe" content|xex "disc.cue" "folder"`.

After changing `title\title.json` or an icon, run `tools\make_spa.py`. After adding source files,
run `tools\make_vcxproj.py`.

### Why fix_sdk_libs.py

In the RXDK-360 install this was made with, `lib\xbox\kernel_import.a` holds a 32-bit ELF object while
the compiler makes 64-bit ones, and `libcompat.a` is missing, so clang projects do not link. The
script writes corrected copies to `lib\` here. The project links those; the SDK is not changed.

### The project's own Link target

The clang toolset's `Link` target runs its task twice in every build, and the second run can stop with
"pack failed". `XenonHearth.vcxproj` replaces it with one that runs once.

### Test builds

Define `XH_AUTOTEST` to play a fixed input script and log checksums of picture, sound and memory.
`tools\pc` builds the same machine for a PC; `fhrun <cue> --native --inputs
FireHearth\recomp\tests\gameplay_inputs.txt --crc` prints the checksums to compare with (`--threads`
uses worker threads as the console does; `--irq-delay 0` gives FireHearth's exact timing). `XH_UITEST`
presses its way through the menus; it overwrites the save, so use a spare profile.

## Achievements (12, 200G)

Names and conditions of nine, and all icons but one, come from the RetroAchievements set by lordpsycho
(https://retroachievements.org/game/14528). Masters of Magic, A Queen's Ransom and Legend of Cefiro
are XenonHearth's own.

## Credits

- FireHearth by DanimanX and contributors: MIT, see LICENSE.
- Musashi 68000 by Karl Stenerud; SoftFloat by John R. Hauser; stb_image by Sean Barrett: see their files.
- Menu font drawn from DejaVu Sans Condensed.
- Magic Knight Rayearth belongs to CLAMP, Kodansha, Sega and the other rights holders.
  Do not share `gen\`, `media\disc\`, `build\` or `package\`: they contain the game.
  `default.xex`, also inside the installer, contains the game's program translated to PowerPC.
