# The console's side: `port/sdk`

This folder has what the game expects from the console, and the port's menu and test tools. SDK is the name of Nintendo's library for the GameCube.

The code here uses Aurora's headers, never the game's. Code that needs the game's records is in `port/gameview/`. The top of each file says how it works and lists its variables.

## Console

| File | What |
|---|---|
| `main.c` | the start: Aurora, the disc, memory below 4 GB, then the game's own `main` |
| `vi_frame.c` | shows a frame each time the game waits for the screen; keys, game speed, pause |
| `pad_input.c` | the keyboard, and the scripted controller for test runs |
| `os_extra.c`, `ar_extra.c` | parts that Aurora lacks: alarms, reset, language, audio memory |
| `gx_extra.c` | the same for graphics; also drops a copy of the screen when its memory is used for another texture |
| `sdk_unnamed.c` | a few SDK functions that Aurora lacks |
| `hw_dummy.c` | plain memory in place of hardware registers |
| `mwcc_intrinsics.c` | instructions that the original compiler has built in |
| `msl_extra.c` | the game's own `rand`, because the PC's returns a different range, and a few missing tables |
| `dvd_timing.c`, `dvd_shadow.c` | reads as slow as on the real drive ([why](../notes/port_loaders.md#loading-time)) |
| `mem_foreign.c`, `narrowret.c`, `lbloff.c` | calls that work on the GameCube only because of its memory layout or registers, made safe |

## Files from the disc

The `loader_*.c` files convert the game's files, and `saveblob.c` the save: [port_loaders.md](../notes/port_loaders.md).

## Sound

`audio_pc.c` lets MusyX, the sound library, produce 5 ms of sound at a time. A thread of the port passes it to SDL. One lock does the job of "interrupts off" on the console.

`audio_stretch.cpp` adapts the sound when the game runs faster, with the pitch kept or raised.

To test sound, use `SDL_AUDIO_DRIVER=dummy` or `disk`. `port/tools/run/runaudio.sh` records it and `port/tools/audiocheck.py` (needs `SOAL_TOOLS`) judges the recording.

## Picture

`widescreen.c`, `interp.cpp` and `hdtex.cpp`: [graphics.md](../notes/graphics.md).

## Menu and overlays

| File | What |
|---|---|
| `escmenu.cpp` | the Esc menu |
| `escmenu_game.c` | what its Party and Inventory tabs read and change |
| `debug_overlay.cpp` | time, frame and frame rate (F3) |
| `tracker.cpp` | chests still to find (F4) and the items enemies drop (F5); needs `SOAL_TOOLS` |
| `discovery.cpp` | discoveries on the world map still to find; needs `SOAL_TOOLS` |
| `gamestate.c` | what the game is doing: field, dialogue, battle and so on. It only reads |
| `fasttext.c` | turns messages by itself at the fast speed |

What `SOAL_TOOLS` is: [parts that are not public](../README.md#parts-that-are-not-public).

## Testing

| File | What |
|---|---|
| `warp.c` | goes to any area; the stage select (F2) |
| `encounter.c`, `btl_pc.c` | start any battle, choose what the enemies do |
| `snapshot.c` | F1: writes the state of the game as a `.gci` file to `~/Documents/soa-snapshots/` |
| `heapwalk.c`, `heapcheck.c` | find memory that was overwritten |

A snapshot is for a save editor. The game itself does not load it.
