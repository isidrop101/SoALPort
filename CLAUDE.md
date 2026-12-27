# Skies of Arcadia Legends: PC port

Aurora port of the decompilation. Source of the game: `../SoALDecomp` (`$SOAL_DECOMP`).

Start with `README.md`, then `port/README.md`: how it works, the checks, the switches. A crash or a glitch: `port/notes/bugs/README.md` first (same function or symptom?), then `fixed.md` beside it.

The rules:

- Follow "Rules" in `port/README.md`. It also lists the generated files, which are never edited by hand.
- No names of private folders in tracked files.
- How to change a line of the game: `port/README.md`, "Changing the game's code".
- After a change in `SoALDecomp`: `patches.py check`, `overrides.py --check`, `hostcheck.py`, and `allocscan.py` on the changed files.
- Bugs of the original game go to `original.md` and are not fixed.
- Comments: no history, no names of people.
- Documentation: plain English, short sentences, no hard wraps, each thing explained in one place.
