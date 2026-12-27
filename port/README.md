# The port, for developers

How the port works, how to change it, and how to test it. To build and play, see the [front page](../README.md).

**On this page:** [the decompilation](#the-decompilation) · [folders](#folders) · [how it works](#how-it-works) · [changing the game's code](#changing-the-games-code) · [rules](#rules) · [checks](#checks) · [parts that are not public](#parts-that-are-not-public) · [runs without a window](#runs-without-a-window) · [switches](#switches)

## The decompilation

[`SoALDecomp`](https://github.com/isidrop101/SoALDecomp) is the source of the game in C. It builds a program identical to the original, and knows nothing of this port. This repository reads it and never writes to it.

The port looks for it next to its own folder, or at `$SOAL_DECOMP`. Tables and text are generated into the build folder from your own `main.dol`, the game's program file.

## Folders

The [front page](../README.md#what-is-in-the-repository) lists them. In addition:

- `include/` has headers that come before the game's: integer types, graphics, and `prelude.h`, which goes into every file. `include/hooks/` has the macros that the patches use.
- `cmake/routes.txt` lists hooked functions that are called inside their own file ([hooks](#hooks)).
- `tools/run/` has the scripts that run the game without a window.
- `notes/` has the pages on [the disc's files](notes/port_loaders.md), [graphics](notes/graphics.md) and [bugs](notes/bugs/README.md).

## How it works

### Pointers of 4 bytes

The game was written for a 32-bit console, and the files on the disc have room for 4-byte pointers. The port is a 64-bit program, whose pointers have 8 bytes.

The game's memory, its stack and its data therefore all lie at low addresses, below 2 GB, where 4 bytes are enough. `sdk/main.c` arranges this and stops the program if an address is too high.

In records that must keep the console's layout, a pointer is written `NJPTR(T)`. That is `T* __ptr32`, a 4-byte pointer that clang converts at every use.

### Byte order

The GameCube stores the highest byte of a number first, a PC the lowest. Files from the disc are converted once, when they are loaded: [port_loaders.md](notes/port_loaders.md).

The tables inside `main.dol` are written as C by `tools/data2c.py`, with the types in `data/types*.tsv`. If a table is declared there as single bytes but holds larger numbers, they are not swapped.

### Hooks

A hook replaces a function of the game without changing its source. It uses the linker option `-Wl,--wrap=NAME`, listed in `CMakeLists.txt`.

A call from inside the file that defines the function does not reach the hook. For those, `tools/wraproute.py` compiles a changed copy of the file, following `cmake/routes.txt`.

### Missing functions

A function that nothing defines is replaced at link time by one that prints its name and stops the program (`tools/gen_stubs.py`).

## Changing the game's code

A line that has to differ on a PC is a patch:

```sh
python3 port/tools/patches.py edit FILE   # then change .patched/FILE
python3 port/tools/patches.py save
```

`.patched/` holds copies of the game's files with the patches on them, and the build uses these copies.

When the decompilation has changed the same lines, the build stops. Run `merge`, resolve the conflicts that it leaves in `.patched/`, then `save`:

```sh
python3 port/tools/patches.py merge
python3 port/tools/patches.py save
```

If much of a file differs, rewrite the file in `override/` with `tools/overrides.py --new`. Each such file names the original it follows.

An option that changes how the game plays belongs in [`qol/`](qol/README.md).

## Rules

- No game data in the repository: no disc, `main.dol`, save or extracted file, no table of values, no on-screen text. A few names and labels are the exception, in the port's own menu and in the list of bugs. The only pictures of the game are the four in `docs/screenshots/`. Reports of the tools go to `.reports/`, which git ignores.
- No paths of one computer. They stand in `local.env`, which git ignores too.
- `SoALDecomp` stays free of the port: no macro, no `#ifdef`, no comment for it.
- The port is meant to play like the original. What changes how it plays is an [option](qol/README.md), off by default. There is no support for mods.
- A bug that is not fixed gets an entry in the [list of bugs](notes/bugs/README.md).
- A comment says what the code does not show.

These files are generated. Do not edit them by hand:

| File | Written by |
|---|---|
| `.patched/`, `.reports/` | the tools |
| `port/data/types*.tsv` | `data2c.py types --write`; rows marked `hand` are kept |
| `port/notes/data2c_spans.tsv` | `data2c.py check --write` |
| `port/sdk/narrowret.c` | `abicheck.py --gen port/sdk/narrowret.c` |
| `port/sdk/lbloff_tbl.inc`, `port/data/lbloff_bytes.tsv` | `labeloff.py --gen-table` |
| `port/sdk/btlcmd_layout.inc` | `cmdlayout.py --disc <decompressed files> --write port/sdk/btlcmd_layout.inc` |

## Checks

Run them with `python3 port/tools/<name>`. After a change in the decompilation, run at least the first three rows, and `allocscan.py` on the changed files.

| Command | Finds |
|---|---|
| `patches.py check` | a patch that no longer fits |
| `overrides.py --check` | a rewritten file whose original has changed |
| `hostcheck.py` | files that do not compile on a PC, and dangerous casts |
| `allocscan.py` | memory requested with the console's size for a record that is larger here |
| `wrapcheck.py` | hooks that are never reached |
| `abicheck.py`, `protocheck.py` | callers that disagree with a function about its types |
| `viewcheck.py`, `blockview.py`, `declcheck.py`, `rawoff.py` | two descriptions of one record that differ in 64 bit |
| `colorpun.py`, `vlistcheck.py`, `texlistcheck.py`, `ptrpointee.py`, `gx_rawregs.py` | special cases of byte order, pointers and direct hardware access |
| `data2c.py check` | generated tables that differ from `main.dol` |
| `test_*.py` | faults in the tools themselves |

## Parts that are not public

A few parts use a folder that is not published, with decoders of the disc's files and tables of chests, discoveries and item drops. The variable `SOAL_TOOLS` holds its path. Without it, the game builds and plays the same, but these are missing:

- the tracker: the lists of chests, discoveries and item drops, with the keys F4 and F5 and the Tracker tab of the menu
- the tools `sctcheck.py`, `audiocheck.py` and `warp_areas.py`, which say so and stop
- `warpsweep.py`, which needs the list of areas from `warp_areas.py`, and the last step of `run/runaudio.sh`, which judges the recording

Other pages mark them with "needs `SOAL_TOOLS`".

## Runs without a window

Copy `local.env.example` to `local.env` and fill in your discs. You need Xvfb, ImageMagick and Mesa's software Vulkan (lavapipe); some scripts also need gdb, `xvfb-run`, or numpy and Pillow for Python. Every run has its own settings and memory card.

```sh
port/tools/run/shotat.sh NAME 1000,1600 SOA_FAST=1                          # pictures of frames 1000 and 1600
SOA_CARD_SRC=<folder with .gci> port/tools/run/shotat.sh NAME 4500 ...      # with a save
```

| Script | What it does |
|---|---|
| `shotat.sh` | takes pictures at given frames |
| `evrun.sh` | loads a save, goes to an area, runs events, takes pictures |
| `runaudio.sh`, `audiospeed.sh` | record the sound |
| `shipbot.py` | plays the first turns of a ship battle, through gdb; how is at its top |

`port/tools/warpsweep.py` (needs `SOAL_TOOLS`) visits areas one after the other, with `--all` every area. It uses the American version.

`port/tools/run/play.sh` opens a normal window instead. It runs the game under gdb, so that a crash leaves its call stack in the log.

`SOA_VERSION=us`, `jp` or `eu` picks the version for these scripts. The Python tools take only the codes of the front page, such as `GEAP8P`. `SOA_GDB=1` runs a test under gdb.

## Switches

These are environment variables. They win over the settings file, and `SOA_SETTINGS=0` ignores that file.

A *frame* below is the number called "frame" in the F3 overlay: one wait of the game for the screen, 60 per second at normal speed. The game draws a new image on every second one, 30 per second.

An *area* is one map of the game. Its name has a number and a letter, such as `a002d`; its script file is called `me002d`. `SOA_WARP` takes the name of the file.

### Input and time

| Variable | What it does |
|---|---|
| `SOA_PAD_SCRIPT="900:START,1000:A*20,2600-9000/60:A"` | presses buttons: frame, button, how long; or a range with a step |
| `SOA_PAD_STICK=<10-127>` | how far `SU`, `SD`, `SL` and `SR` push the stick in such a script; 60 is a walk |
| `SOA_HOLD_AT=<frames>`, `SOA_HOLD_SEC=<n>` | stops at these frames for a picture, 3 seconds by default |
| `SOA_FAST=1`, `SOA_FAST_UNTIL=<frame>` | starts at the fast speed, until this frame |
| `SOA_FAST_MID`, `SOA_FAST_SPEED` | the two speeds of the Space key |
| `SOA_FAST_TEXT=0`, `SOA_FAST_TEXT_MS=<n>` | at the fast speed, messages turn by themselves after 700 ms: switch it off, or change the time |
| `SOA_DVD_FAST=1`, `SOA_DVD_RATE`, `SOA_DVD_SEEK_US` | the speed of the disc drive ([why it matters](notes/port_loaders.md#loading-time)) |

### Going somewhere

| Variable | What it does |
|---|---|
| `SOA_WARP=me002a`, `SOA_WARP_AT=<frame>` | goes to an area; numbers from 500 are ship battles |
| `SOA_TELE=x,y,z,<angle>,<delay>` | puts the player somewhere in the area; with `SOA_TELE_ABS=1` the delay is a frame |
| `SOA_EVENT="frame:id,..."` | runs an event of the area's script: a door, a person, a chest |
| `SOA_SHOP=<n>`, `SOA_SHOP_AT=<frame>` | opens a shop |
| `SOA_SAVEREQ=<frame>` | opens the save screen |
| `SOA_STAGESELECT_AT=<frame>` | opens the stage select |
| `SOA_RESET_AT=<frame>` | goes back to the title |
| `SOA_ESCMENU_AT=<frame>`, `SOA_ESCMENU_TAB=<name>` | opens the Esc menu |

### Battles

| Variable | What it does |
|---|---|
| `SOA_ENC_BUTTON=1` | starts a battle when B is pressed |
| `SOA_ENC_EVERY=<n>` | starts a battle after n steps; with `SOA_TEST_HEAL=1` the party has full HP before each |
| `SOA_BTL_FORCE=<enemies>,<stage>` | which battle: the number of a group of enemies of the area, and a battle stage |
| `SOA_BTL_FORCE_AUTO=<n>` | starts that battle by itself after n steps |
| `SOA_CHAPTER=<n>` | the chapter of the world map, for `SOA_WARP=me099a` |
| `SOA_ENC_DEBUG=1` | prints how the game chose each battle on the world map |
| `SOA_BTL_STORY=<group>,<stage>` | a battle of the story instead |
| `SOA_BTL_PARTY=0,1,3,-1`, `SOA_BTL_ENEMIES=<id>,...` | its characters (-1 = empty) and enemies |
| `SOA_BTL_SP=<n>` | spirit points at the start |
| `SOA_BTL_KEYS="@DOWN:30,A,A:60"` | button presses; `@` waits until the command ring is up |
| `SOA_BTL_EACT=auto`, `SOA_BTL_EACT_EXIT=1` | enemies use all their special attacks in turn; stops when all were seen |
| `SOA_BTL_TRACE=1` | prints the effect commands as they run |
| `SOA_BTL_LOG=1` | prints the effect commands that a file contains |
| `SOA_BTL_SKIPCMD=<id>,...` | leaves out some effect commands |

### Finding bugs

| Variable | What it does |
|---|---|
| `SOA_MEM_POISON=1` | fills freed memory, so that a late read fails at once; with `2`, a late write too |
| `SOA_HEAP_CHECK=<n>` | checks the memory lists every n frames; `SOA_HEAP_CHECK_ABORT=1` stops at the first fault |
| `SOA_AUDIO=0`, `SOA_AUDIO_WAV=<file>` | no sound; or record it |
| `SOA_OVERLAY=0` | hides the F3 overlay at the start |
| `SOA_STATE_LOG=0` or `2` | hides the log of what the game is doing, or prints more |
| `SOA_FPS=1`, `SOA_DVD_LOG=1`, `SOA_AUDIO_LOG=1`, `SOA_COPY_LOG=1` | logs of frame rate, disc, sound, screen copies |
| `SOA_POSLOG=<n>` | prints the player's position every n frames |
| `SOA_WIDE_TRACE=<frame>` | prints everything drawn in one frame |

### Settings for one run

- Picture: `SOA_ASPECT`, `SOA_FPS_MODE`, `SOA_SCALE`, `SOA_MSAA`, `SOA_ANISO`.
- Game: `SOA_LANGUAGE`, `SOA_WALK_SPEED`, `SOA_SHIP_SPEED`, `SOA_CLIMB_SPEED`, `SOA_QOL=noenc,encbtn,loot`.
- Tracker (needs `SOAL_TOOLS`): `SOA_TRACKER=0` to `2` for the chests, `SOA_LOOT_LIST=0` to `3` for the item drops.

Variables that concern one file only are listed at the top of that file.
