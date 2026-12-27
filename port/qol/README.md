# Options that change how the game plays

Everything here is off by default. The port then plays like the GameCube game: each option works through [hooks](../README.md#hooks), and a hook whose option is off calls the original function.

The options are in the Esc menu, on the QoL tab ("quality of life"). A change works at once and is saved in `~/.local/share/Skies of Arcadia Legends/soa_qol.ini`. For one run, `SOA_QOL=noenc,encbtn,loot` wins over the file; an empty list means none.

| Option | Key | What it does |
|---|---|---|
| No random encounters | `noenc` | the game's own roll never succeeds; story battles still start |
| Battle on B | `encbtn` | B starts a battle from the area's own list, on foot or on the ship |
| Loot booster | `loot` | better odds for item drops, below |

The first two are in `port/sdk/encounter.c`.

## Loot booster

It raises the chance that an enemy drops an item, in normal and in ship battles.

```
chance = base x (mult + dmult x misses) + flat + dflat x misses
```

| Name | Default | What it is |
|---|---|---|
| `base` | | the game's own chance, in percent |
| `mult` | 1 | multiplies it |
| `flat` | 0 | adds percentage points |
| `dmult`, `dflat` | 0 | what `mult` and `flat` grow by with every miss |
| `misses` | | how often the item did not drop; kept for each item, back to 0 when it drops |

With the defaults the chances are those of the game. An item that an enemy never drops is not changed.

The mode says how many items an enemy can drop:

- mode 0: one drop per enemy, the rarest item tried first
- mode 1: several drops at once
- mode 2: one drop per enemy, and the item that dropped last moves to the end of the order

Settings and counters are in `soa_loot.ini`. `SOA_LOOT=flat,mult,dflat,dmult,mode` sets them for one run.

## Gameplay speed

Faster walking, climbing and sailing is on another tab: Speed, Gameplay speed. Each value goes from x1, the default, to x4; the variables below take a percentage, up to 800.

Only the player moves faster. The game speed of the Space key is something else: it also speeds up other people, the camera, the water and the music.

It works only while the player is in control: walking in the field, or sailing on the world map. It is never active in cutscenes.

<details>
<summary>How it works, and its test variables</summary>

- On foot, the hook on `fldPlUpdate` runs the player's whole step several times per frame, and draws only the last. Ladders, ropes and bars use the same step.
- At sea, the hook on `fldShipMove` multiplies the distance and leaves the steering alone.
- `fldPlShadowDraw`, `fldPlSlopeStep` and `fldPlMdlDrawShadow` are hooked for the extra steps.
- In code: `soa_move_set_speeds(walk, ship, climb)` and `soa_move_get_active(&walk, &ship, &climb)` in `host/qol.h`.
- `SOA_WALK_SPEED`, `SOA_SHIP_SPEED` and `SOA_CLIMB_SPEED` win over the menu.
- `SOA_MOVE_SCHED="frame:walk:ship:climb,..."` changes all three at a given frame.
- `SOA_MOVE_LOG=1` prints every 30th step of the player, `2` every step: position, action, animation frame, encounter counter.

</details>

## Files

| File | What |
|---|---|
| `host/qol.h`, `host/qol.c` | the switches, the settings file, `SOA_QOL` |
| `host/qol_tab.cpp` | the tab in the menu |
| `host/loot.c`, `host/loot_ui.cpp` | settings, counters, formula and on-screen note of the loot booster |
| `game/loot.c` | its hooks in the game |
| `game/movespeed.c` | the gameplay speed |

`host/` is built like `port/sdk/`, without the game's headers. `game/` is built like the game, with them.

## Adding an option

1. Add an id to `soa_qol_id` in `host/qol.h`, and a row to `k_info[]` in `host/qol.c`: key, title, one or two sentences.
2. Start every hook with `if (!soa_qol_on(SOA_QOL_X)) return __real_...(...);` and list it in `SOA_QOL_WRAPS` in `port/CMakeLists.txt`.

A fix that the port needs in any case goes into `port/sdk/` or `port/gameview/` instead.
