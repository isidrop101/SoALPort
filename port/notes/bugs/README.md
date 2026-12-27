# Open bugs

Bugs of the port that are not fixed: not reproduced, seen only now and then, or put off. After a crash or a glitch, look here first for the same place, function or symptom.

- [fixed.md](fixed.md): bugs that are fixed, and their causes.
- [original.md](original.md): bugs that the GameCube game has too. They are not fixed.

Codes such as `a008a` are the names of [areas](../../README.md#switches).

| Id | Where | Symptom | State |
|---|---|---|---|
| [B001](#b001-and-b034-crash-when-leaving-a-town) | Maramba inn (`a008a`) | crash when leaving town after a night at the inn | now and then |
| [B002](#b002-----on-the-results) | battle results | `---` for the magic points to the next level | seen once |
| B003 | battle won | the screen is black twice, about 200 ms, when the camera is on Drachma | not looked at |
| B004 | Shrine Island boss | white screen at the start | not checked in later builds |
| B005 | battles | pink trail of a weapon | not looked at |
| B006 | Shrine Island | a line of flames needs two passes | not looked at |
| [B007](#b007-numbers-that-do-not-fit-in-a-byte) | the code in general | a wrong value when a number does not fit in a byte | one place fixed |
| [B017](#b017-no-second-round-against-the-lynx) | ship battle against the Lynx (`a507a`) | no input after the first round | not reproduced |
| [B031](#b031-wrong-marks-in-the-loot-list) | list of enemy drops | an enemy without a name; items marked as owned in a new game | cause known |
| [B034](#b001-and-b034-crash-when-leaving-a-town) | leaving the Deserted Island (`a017a` to `a222a`) | crash | now and then |
| B035 | Daccat's Island (`a115b`), the puzzle with the pillars | parts move wrongly | not reproduced; its second stage was replayed without a fault |
| [B042](#b042-the-cham-icon-indoors) | Esperanza (`a018a`), in a building | the icon shows for a Cham outside | probably in the original too |
| [B099](#b099-a-unit-outside-the-battle-grid) | story battle, first round | crash in `btlRunRecords` | seen once |

## B001 and B034: crash when leaving a town

Both crash while the game clears the area: `fldLeave` → `fldModeTerm` → `fldObjSetFree` → `tasKill`. The end function of an object follows a pointer into data that is already gone.

- B001 goes through `fldActKill`, `fldAct_wallmot` (state 0xFF) and `recGroupRelease`, while a house is unloaded (`fld_act_house.c`). The object's `ent->own` points into the file of a house. The objects of that kind in the inn are the save point (4411) and 23021 to 23023.
- B034 goes through the end of the player, `sbGeffDestroy`, `fldObjGetTaskByNo` and `fldObjFindNoInFile`. The list of loaded files held one with a readable header and a bad record pointer. `port/gameview/fldobjguard.c` now skips such a file and logs `soa: B034`.

Neither came back when the same steps were replayed from the save just before. So it depends on something earlier in the session.

B040, which is fixed, was a fault in the same place: textures were never released, and later written to in freed memory. It may have been the cause of both. The next step is long sessions in towns with `SOA_MEM_POISON=2`.

## B002: `---` on the results

The character had 12 experience points of a colour at level 0, although level 1 needs 7. The next battle corrected the level. What gave the experience without the level is not known.

## B007: numbers that do not fit in a byte

When a floating-point number outside the range of a byte is stored in one, the GameCube and the PC give different results. One such place is fixed with `PPCF2B` (`hooks/nj_ptr.h`). No tool looks for the others.

## B017: no second round against the Lynx

The clock stands still at the end of round 1 (`sbClockStep` 0, `sbTurn` 4) while an event runs. Either the script waits at the end of its round, or `ev[0x101]` never goes back to 0.

It happened right after the fight against Recumen, in a build where the records of that fight were still wrong ([B016](fixed.md#ship-battles)). Going straight to `a507a` works for several rounds.

If it comes back, print `sbClockPos`, `sbClockStep`, `sbPartList->total`, `sbPartCur->start`, `gameEventBlock[0x80..0x83]` and `gameEventBlock[0x100..0x102]`.

## B031: wrong marks in the loot list

This list exists only in builds with [`SOAL_TOOLS`](../../README.md#parts-that-are-not-public).

`soa_loot_seen.txt` is one list for all saves, so a new game shows the marks of another. It should be kept for each save, or read from the inventory.

The enemy without a name, in the first area, has only a Japanese name in the tables.

## B042: the Cham icon indoors

`esaDistUpdate` measures the plain distance and does not look for walls. That is the game's own code, so the original should do the same. It has not been checked in Dolphin.

## B099: a unit outside the battle grid

The upper half of the pointer `btlState.recsA` was `0x00030000`.

`btlGridRestamp` writes a cell of the grid without checking the range. The wrong byte is `grid[-1][-1]`, and its value is the number of a unit: a unit stood outside the grid in both directions. This is the suspected cause, not a proven one.

`port/gameview/btlgridguard.c` now refuses the write and logs `soa: B099`. It has not happened since. If it crashes again, set a watchpoint on `(char*)&btlState + 0x14`.

## Looks wrong, but is not a bug of the port

- The Great Silver Shrine is upside down from outside (`a028a`). `fldCamEnter` turns the camera over for exactly this area. It has not been compared with Dolphin.
- The screen stays black after a warp to `me101c`, `me106b` or `me115c`. Their scripts wait for the scene that leads there.

## Adding a bug

Give it the next id and a row, and a section if there is more to say. Do not add logs, saves or pictures to the repository. When it is fixed, move it to [fixed.md](fixed.md).

To find the cause, use `SOA_MEM_POISON` and `SOA_HEAP_CHECK` ([switches](../../README.md#finding-bugs)), `port/tools/run/evrun.sh`, and `port/tools/run/heapwatch.gdb`.
