# Fixed bugs

What was wrong and why, for whoever meets something similar. Comments in the code use these ids. Bugs that are still there: [open bugs](README.md).

## The causes

Nearly all bugs have one of these six causes. Each entry below names it in italics.

| Cause | What it means |
|---|---|
| Layout | a record with pointers is larger on a PC, and some code still used the GameCube's offsets |
| Size | memory was requested, cleared or copied with the GameCube's size |
| Byte order | data was swapped at the wrong width, or not at all because its C type was too narrow |
| Caller | a function and its caller disagree about a type, which the GameCube's registers hid |
| Instruction | the GameCube's processor gives a result where a PC stops, or gives another one |
| Port | a mistake in the port's own code |

## Field and scripts

- `B106` European version, scripts. One message in five with every four letters reversed.
  *Port:* Text was recognised by the rules of Shift-JIS, but Europe has one byte per character.
- `B105` Leaving an area while the treasure sonar is open. Crash.
  *Other:* The original draws with textures it has just freed, which does no harm there. The sonar no longer draws once the field is torn down.
- `B101` All files opened by name; NaN tests. Names with a doubled ending.
  *Port:* `__upper_map` and `__float_nan` of the C library were missing and read as zero. Now in `sdk/msl_extra.c`; `gen_stubs.py` warns about such data.
- `B100` Smoke effects. Crash.
  *Size:* A matrix stack was declared with one entry too many, so the generated data put it at the wrong place.
- `B047` Follow cameras of the field. Not seen in play.
  *Layout:* `camFov` read and cleared 8 bytes behind the camera's record.
- `B043` Esperanza, the rooftop house. No roof on arrival.
  *Port:* With fast climbing the player reached the top while an earlier event still ran, and the game dropped the second event.
- `B041` Grand Fortress docks, cutscene. The crystals in Enrique's hands missing.
  *Byte order:* The tag of a hand was read as 4 bytes from a list that is swapped in units of 2 ([`NJ_PL32`](../port_loaders.md#row-5-ninja-models-and-motions)).
- `B040` Leaving Horteka. Crash in the teardown.
  *Layout:* `resRelease` went back 4 bytes to a header that has 8, so textures were never released and later written to.
- `B039` Grand Fortress, searchlights. Caught again right after the battle.
  *Layout:* A table of functions was read as 4-byte numbers, so the lamps were drawn by the wrong function, which also moved them.
- `B037` Start of a battle. Crash.
  *Size:* The table of actors was only half cleared between two battles.
- `B036` Nasrad, a ladder mounted from the top. The player stuck on top.
  *Port:* Fast climbing ran the first two steps of mounting in one picture.
- `B033` Discovery page. The dark band 55 lines too high.
  *Size:* A list head copied with the GameCube's size, without its position.
- `B032` The event after the ship battle before the whale. Crash.
  *Layout:* A camera spline read through a second description of its record, with numbers in place of pointers.
- `B029` Second demo before the title. Crash.
  *Instruction:* Division by zero, which the PowerPC ignores (`PPCMOD`).
- `B028` Discovery list. No warning before Domingo takes a discovery.
  *Port:* The game has two deadlines, the list knew one.
- `B025` Ground tests of cameras and effects. Not seen in play.
  *Size:* Ten local records 4 bytes shorter than what the function fills in.
- `B024` Rixis, "City of Mist". The party invisible, then falling from the sky.
  *Layout:* The floating stones stored their position as their scale, which made an invisible floor.
- `B013`, `B014` Temple of Pyrynn, objects with changing materials. Crash on changing the area.
  *Layout:* These files used bare offsets; now they use the game's records.
- `B015` Temple of Pyrynn, water. Wrong streams.
  *Layout:* A 4-byte slot and the count behind it read as one pointer.
- `B008`, `B009`, `B011` Temple of Pyrynn, round stones. Crash when riding one; no way to step off.
  *Layout and byte order:* Two records were read with the GameCube's offsets, and the box that searches the ground was declared as bytes.
- `B012` The field camera's size, a ship battle effect, the staff roll. Not seen in play.
  *Byte order:* The same cause as B011. A declaration as bytes hides numbers from the generator. `bytelabels.py` and `data2c.py padscan` find them.

## Menus and shops

- `B104` Ally menu in battle, parts of fighters, messages. Not seen in play.
  *Size:* Blocks allocated with the GameCube's size. `allocscan.py` finds them.
- `B045` Shops, wanted list. Half-drawn menu after pressing A quickly.
  *Layout:* The task header is larger, so "is it still moving" read the wrong field.
- `B027` Guild, "Buy Info.". A name with its letters mixed up.
  *Byte order:* A text declared as words.
- `B023` Ship weapon in a shop. Crash.
  *Byte order:* A table of four icons declared as one number.
- `B020` START menu on the world map. Black boxes.
  *Byte order:* The table of texture positions declared as bytes.

## Battles

- `B030` A fighter turning to its target. Turns the long way round.
  *Caller:* An angle declared as unsigned on one side only.
- `B026` Effects that draw a picture of the screen, first seen at the boss of Rixis. A frozen picture, yellow-green.
  *Byte order:* A colour written as four bytes and read as one word (`ARGB_FIELDS`).
- `B018` Last battle in the Temple of Pyrynn. The lava swells through the floor.
  *Byte order:* The axis of a wave is a byte in a record that was swapped as words.

## Ship battles

- `B103` Sparks, first seen in the engine room of the Delphinus. Crash.
  *Size:* The points of a line were placed where the GameCube's header ends.
- `B102` The intro, and every blend of two motions. Crash.
  *Layout:* Two descriptions of a pair of motions.
- `B044` Guard. One purple arc in place of a green sphere.
  *Layout:* Two descriptions of a ring of the shield; its colour was read in the wrong byte order.
- `B022` Cutscenes of special attacks. The camera does not move.
  *Layout:* A list of cameras with native pointers.
- `B021` The same effect twice. Crash.
  *Size:* Only half of the index of objects was cleared.
- `B019` Guns on the port side. Shots miss, the enemy cannot fire.
  *Caller:* A negative angle given to a function that takes an unsigned one. `protocheck.py --narrow` lists such pairs.
- `B016` The Gigas. Slide without walking.
  *Layout:* A pointer moved all later fields of the record.

## Picture

- `B046` Under water, widescreen. The sides without the water effect.
  *Port:* The effect is a copy of the screen drawn in strips; copy and strips now cover the full width.

B038 was not a bug of the port: it is [O001](original.md#o001-a-second-vyse-in-nasr) of the original.
