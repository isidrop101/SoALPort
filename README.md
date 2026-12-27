<h1 align="center">Skies of Arcadia Legends: PC port</h1>

<p align="center">
  <img alt="Status: beta" src="https://img.shields.io/badge/Status-beta-orange">
  <img alt="Platform: Linux x86-64" src="https://img.shields.io/badge/Platform-Linux%20x86--64-blue">
  <a href="LICENSE"><img alt="License: MIT" src="https://img.shields.io/badge/License-MIT-lightgrey"></a>
</p>

The GameCube game **Skies of Arcadia Legends** as a native Linux program. It is not an emulator: it compiles the C source of the [decompilation](https://github.com/isidrop101/SoALDecomp), the game's code written again in C, and runs it on [Aurora](https://github.com/encounter/aurora). Aurora is a library that does the work of the console's graphics, controller and disc hardware.

**This is a beta.** The game starts and runs, but expect problems: see [Status](#status).

- It aims to play like the original. Options that change how it plays are off by default.
- It runs the American, Japanese and European versions. The European one lets you choose the language.
- In the menu (Esc): widescreen, 60 to 120 frames per second, HD texture packs made for Dolphin, a volume each for music, effects and voices, game speed, and a few conveniences such as switching random encounters off. An editor changes levels, money and items.

<table>
  <tr>
    <td><img alt="Sailing past an island in the sky" src="docs/screenshots/sailing.jpg"></td>
    <td><img alt="In front of a temple" src="docs/screenshots/temple.jpg"></td>
  </tr>
  <tr>
    <td><img alt="Choosing a command in a battle" src="docs/screenshots/battle.jpg"></td>
    <td><img alt="The Video tab of the menu" src="docs/screenshots/menu.jpg"></td>
  </tr>
</table>

> [!IMPORTANT]
> **This repository contains no game data.** You need your own copy of the game.

## What you need

- Linux on x86-64, and a GPU with Vulkan
- your disc image of the game, for example as ISO or RVZ
- [`SoALDecomp`](https://github.com/isidrop101/SoALDecomp), the decompilation, built with your disc
- clang, CMake 3.25 or newer, Ninja, Python 3 and git
- the development packages for SDL3, the library for window, controller and sound

On Fedora, with X11 for the window and ALSA for the sound:

```sh
sudo dnf install clang cmake ninja-build python3 git alsa-lib-devel libX11-devel libXcursor-devel libXext-devel libXfixes-devel libXi-devel libXrandr-devel libXScrnSaver-devel libXtst-devel
```

For other systems, SDL has [a list of packages](https://github.com/libsdl-org/SDL/blob/main/docs/README-linux.md).

Only Linux on x86-64 is supported. Windows has not been tried. Macs with ARM processors cannot work as it is now: the port needs memory addresses below 4 GB, and macOS does not give them there.

## Build

1. Put `SoALDecomp` in a folder next to this one, or set `SOAL_DECOMP` to its path. Build it as [its README](https://github.com/isidrop101/SoALDecomp#readme) says: the port takes the data tables and the on-screen text from there.
2. In this folder, run the commands below. The first one downloads Aurora, MusyX and Signalsmith Stretch, so it needs a network connection.

   ```sh
   CC=clang CXX=clang++ cmake -S port -B work/build-us -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
   ninja -C work/build-us soa
   ```

   The compiler prints about a thousand warnings, most of them about 32-bit pointers in a 64-bit program. They are expected.

3. Play:

   ```sh
   work/build-us/soa <your disc image>
   ```

### Another version

First build that version in `SoALDecomp`. Then make a second build folder here, with the code of the version in `SOA_VERSION`. For Europe:

```sh
CC=clang CXX=clang++ cmake -S port -B work/build-eu -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DSOA_VERSION=GEAP8P
ninja -C work/build-eu soa
```

| Version | `SOA_VERSION` |
|---|---|
| America (the default) | `GEAE8P` |
| Japan | `GEAJ8P` |
| Europe | `GEAP8P` |

Each program runs only the disc of its own version.

## Play

A gamepad works as it is. Its Back button opens the menu. On the keyboard:

| Key | GameCube | Key | Port |
|---|---|---|---|
| X, Z, C, S | A, B, X, Y | Esc | menu |
| Enter, D | START, Z | Space | game speed: normal, faster, fast |
| Q, W | L, R | P | pause |
| arrows | stick | F11 | full screen |
| I J K L | C-stick | F3 | time and frame rate |
| T F G H | D-pad | | |

For testing there are more keys: F1 writes the state of the game to `~/Documents/soa-snapshots/`, for a save editor (the game cannot load it), and F2 opens the game's own stage select.

Saves and settings are in `~/.local/share/Skies of Arcadia Legends/`. The memory card is a folder of `.gci` files for each region, as in Dolphin.

## What is in the repository

| Path | What |
|---|---|
| `port/patches/` | What differs from the decompilation, one patch per file |
| `port/override/` | The few files of the game that are rewritten for the PC |
| [`port/sdk/`](port/sdk/README.md) | What stands in for the console, the loaders of the disc's files, the menu |
| `port/gameview/` | The port's code that needs the game's own types |
| [`port/qol/`](port/qol/README.md) | The options that change how the game plays |
| `port/data/` | The C types of the game's tables, without values |
| `port/tools/` | Generators, checks and test runs |
| [`port/README.md`](port/README.md) | **For developers, start here:** how the port works, checks, test switches |

More documentation: [the disc's files](port/notes/port_loaders.md), [widescreen, HD textures and frame rate](port/notes/graphics.md), [bugs](port/notes/bugs/README.md).

## Status

The port is in beta. All three versions start and run, but little of the game has been played by hand, and nobody has played it from start to end on this version. Expect crashes and glitches, and save often.

Most testing so far was automatic: short runs that load saves, open menus, visit areas and start battles. The Japanese and European versions had less of it than the American one.

- [Open bugs](port/notes/bugs/README.md)
- [What does not work yet in widescreen](port/notes/graphics.md#widescreen) and [at more than 30 frames per second](port/notes/graphics.md#60-90-and-120-frames-per-second)

## Credits

- [encounter](https://github.com/encounter/aurora): Aurora.
- [AxioDL](https://github.com/AxioDL/musyx): MusyX, the sound library.
- [Signalsmith Audio](https://github.com/Signalsmith-Audio/signalsmith-stretch): Signalsmith Stretch, which keeps the pitch when the game runs faster.

Most of this code was written with AI.

## License

The port's own code is under the MIT license ([`LICENSE`](LICENSE)). The license gives no rights to the game, which belongs to SEGA: the patches, `port/override/` and one file of `port/gameview/` contain lines of its decompiled code, and the screenshots show it.

The build downloads Aurora, MusyX and Signalsmith Stretch, all under the MIT license. The libraries that Aurora brings keep their own licenses.
