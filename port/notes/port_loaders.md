# The disc's files, and how they are converted

The GameCube stores the highest byte of a number first ("big-endian"), a PC the lowest. The files also have room for 4-byte pointers, and a PC uses 8 bytes. This page says how each format is brought from one to the other.

**On this page:** [the rules](#the-rules) · [the formats](#the-formats) · [MLD](#row-2-mld-containers) · [Ninja models](#row-5-ninja-models-and-motions) · [collision](#row-6-collision) · [scripts](#row-7-scripts) · [battles](#row-10-battles) · [loading time](#loading-time)

## The rules

- **Convert where the bytes become a structure**, not where the disc is read. Files are compressed and read in parts. They also reach the game in three ways: from the disc, from audio memory, or from inside an archive. All ways of a format pass through one function, and the conversion is there.
- **Convert once, in place.** Swapping the bytes twice undoes the work. Most loaders recognise a converted file by its first word. The others are called once per load.
- **Swap before relocating.** Relocating means that the game adds an address to the offsets in a file, which makes them pointers. The offset must be in the PC's byte order by then.
- **Keep pointers at 4 bytes.** Records keep the size they have on the disc, so the distances that the game's code uses stay right. The pointers are [`NJPTR`](../README.md#pointers-of-4-bytes).
- **Swap by the right width.** If two 2-byte numbers are swapped as one 4-byte number, they change places. Most bugs of this kind came from a record whose fields were not known exactly.
- **Leave pixels, palettes and sound samples alone.** Aurora and MusyX read the GameCube's formats.

A patch calls a loader through a macro in `port/include/hooks/`: `NJ_LOAD_BLOCK`, `SCT_LOAD`, `BTL_LOAD_*`, `SPR_BANK_LOAD` or `TPL_LOAD`. Single fields use `BE16`, `BE32` or `BE_FIX32` from `be.h` there.

## The formats

Comments in the code use these row numbers. The exact fields of a format are at the top of its loader. The paths in the table start in `port/`.

| Row | Format | Files | Converted by |
|---|---|---|---|
| 0 | AKLZ, the header of compressed files | most files | patch of `akFIO.c` |
| 1 | sound groups of MusyX | `.info`, `.samp` | patch of `snd_driver.c` |
| 2 | MLD, a container of models and textures | `.mld`, and inside `.mlk`, `.sml`, `.mll` | `sdk/loader_mld.c` |
| 3 | GVR textures and texture lists | inside MLD | patches of `mdl_tex_record.c`, `res_read.c`, `resReadHeader.c` |
| 4 | the font | `FontData.US` | patch of `gfx_text.c` |
| 5 | models and motions of Ninja, Sega's graphics library | inside MLD | `sdk/loader_nj.c` |
| 6 | collision (`GOBJ`, `GRND`) | inside MLD | `sdk/loader_nj.c` |
| 7 | scripts | `.sct` | `sdk/loader_sct.c` |
| 8 | sound streams | `.dsp` | `sdk/audio_pc.c` |
| 9 | sprite banks | `HrsBin*.bin` | `sdk/loader_spr.c` |
| 10 | battle tables and archives | `.dat`, `.enp`, `.evp`, `.ect`, `.lmt`, `.std`, `.sml`, `.sst`, `.mlk` | `sdk/loader_btl.c` |
| 10 | enemy behaviour in ship battles | `.tec` | `gameview/sbai.c` |
| | pictures of the memory card | `.tpl` | `sdk/loader_tpl.c` |
| | the save | `.gci` | `sdk/saveblob.c`, when reading and when writing |

In rows 0, 3 and 4 only the header is converted; compressed data and pixels are bytes. In row 1 the game's own reads are converted, and MusyX gets the file unchanged. In row 8 it is the 16 coefficients in the header.

## Row 2: MLD containers

An MLD file has a header, records of 0x68 bytes, lists of numbers that begin with their length, and a bank of textures.

The loader runs when the game asks for texture 0, because every way of loading does that first. It converts only the container. Models and collision are converted when the game relocates them, and texture headers when it reads them.

Two lists can start at the same offset, so the loader remembers what it has swapped. It must not remember an empty list, because something else begins at the same place.

## Row 5: Ninja models and motions

A block has a name of four letters, a size and its data. A block named `POF0` follows, which lists where the pointers are.

| Block | What | Width of its numbers |
|---|---|---|
| `NJCM` | a tree of objects and models | 4 bytes; polygon lists 2 bytes |
| `NJTL` | a texture list | 4 bytes |
| `NMDM`, `NSSM`, `NCAM` | motions of objects, shapes and cameras | 4 bytes, and one pair of 2 bytes at offset 8 |

- Models in a block can be shared. The loader notes what it has swapped, and at which width.
- As a check, every pointer listed in `POF0` must be one that the loader has met. If not, it prints how many it does not know.
- For a block type that it does not know, it converts only the header and prints `no grammar yet`.
- `SOA_NJ_TRACE=1` prints every block.

Polygon lists are swapped in units of 2 bytes. Code that reads 4 bytes from one, such as a colour, must use `NJ_PL32`.

## Row 6: collision

Offsets here count from the place where they are stored. The game's own code turns them into pointers.

The file does not say how long the lists of points are. The loader takes the highest index that a triangle uses.

Some ground blocks have a tree of nodes that no known code reads. The loader swaps it in units of 4 bytes and prints a message.

## Row 7: scripts

A script has a table of labels, the code, and a list of names. The code consists of 4-byte words, with the text of the messages in between.

- The loader needs no list of commands. No command reads anything smaller than 4 bytes, so it swaps every word and leaves out only the text.
- Text begins after a fixed sequence of words, ends with a zero byte, and is filled up to 4 bytes.
- The American and Japanese versions store text as Shift-JIS, a Japanese encoding with one or two bytes per character. Europe uses one byte, so the test for "is this text" is different there ([B106](bugs/fixed.md#field-and-scripts)).
- Some words are stored the wrong way round on the disc itself, left over from the Dreamcast version. The GameCube game repairs them while it runs. The loader gives each word the value that the GameCube reads, and `SCPT_STWBRX` then does the same repair.
- `port/tools/sctcheck.py` ([needs `SOAL_TOOLS`](../README.md#parts-that-are-not-public)) runs the loader over every script of the disc and checks labels, texts and jumps.

The state of the script system, `gScpt`, keeps the console's layout, because much of the code reads it by offset. The record of one running script, `ScptTask`, is a normal PC record.

## Row 10: battles

- Enemy records and party tables are swapped field by field. An enemy record has four single bytes between its 2-byte numbers.
- Effect archives (`.std`) have about a hundred types of record. `port/tools/cmdlayout.py` finds their fields in the code that reads them, and writes `port/sdk/btlcmd_layout.inc`.
- Battle stages (`.sst`) consist of typed blocks. The comment in `loader_btl.c` gives the fields of each type.
- The world map has its encounter tables in an archive. The archive's directory is not converted; the game reads it with `BE32`.
- `SOA_BTL_LOG=1` prints what is converted.

## Loading time

Files must not load too fast. Some scripts start a load and a delayed command together, and rely on the load being slower. With instant reads, the opening of the game stops for good.

`port/sdk/dvd_timing.c` therefore gives every read the time of a real drive: 60 ms, plus the length at 3 MB per second. `SOA_DVD_FAST=1` switches this off.
