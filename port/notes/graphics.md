# Widescreen, HD textures and frame rate

How the three options of the Video tab in the Esc menu work, and what does not work yet. They change neither Aurora nor the game's logic. They are [hooks](../README.md#hooks) on GX, the console's graphics interface, and on a few drawing functions of the game.

## Widescreen

The code is in `port/sdk/widescreen.c`.

The game draws a picture of 640 x 480. The port makes it wider, W x 480, with the original in the middle.

- The 3D view fills the full width. You see more at the sides, and nothing is stretched. The test for what is outside the picture (`njCnkClipModel`) uses the wider view too.
- A flat shape gets the full width if it spans all 640 columns and is one of these: a shape without a texture (fades, bars), a copy of the whole screen, or a texture enlarged 4 times or more (fog, panels). Everything else stays in the middle.
- A full picture that stays 4:3 gets a strip at each side, in the colour of its edge.
- With "HUD at the edges", the battle ring, party panels, minimap, altimeter and compass move to the sides. Their text moves with them.

`SOA_ASPECT=16:9` sets the shape for one run, and `SOA_HUD_EDGES=0` or `1` the position of the panels. `SOA_WIDE_TRACE=<frame>[-<last>]` prints every shape, copy and texture of a frame.

For developers: shapes are held from `GXBegin` to `GXEnd` and judged as a whole. While the game records a display list, a stored sequence of drawing commands, the settings made in it must not reach the GPU. The hooks save and restore them.

**Not solved:**

- Particles, smoke, trails and the lens flare of ship battles disappear at the old 4:3 edges. The files `eff_*` compare with the number 640.
- Damage numbers and cursors, which follow a point in the 3D view, are cut off outside the middle.
- The menu that the X button opens stays 4:3.

## HD textures

The code is in `port/sdk/hdtex.cpp`.

Aurora can replace textures itself, and uses the file names of Dolphin: `tex1_*`, as `.dds` or `.png`. Choose the folder in the menu, or set `SOA_HD_DIR=<folder>`.

A pack made for Dolphin fits, because the port passes the texture's bytes on unchanged and the names are computed from them.

"Dump the game's textures" writes them to files, from the next start on. `SOA_TEX_DUMP=1` does the same.

A `.dds` file is refused if its header gives a number of smaller copies (mipmaps) but lacks the flags for them.

## 60, 90 and 120 frames per second

The code is in `port/sdk/interp.cpp`.

The game runs in fixed steps, 30 per second, and draws one frame per step. The port keeps the steps and adds frames in between. This is called frame interpolation.

1. **Record.** All drawing passes through one function of Aurora, `aurora::gx::fifo::process`. The hook on it keeps the drawing commands of the step instead of running them.
2. **Match.** Each draw is matched with one of the last step that has the same type, vertex count, layout and data. If several look alike, the two must be nearest to each other once the camera's movement is taken out.
3. **Draw.** The added frames are copies of the recording with positions between the two steps. The real frame comes last, because the game may read a copy of the screen in its next step.
4. **Pace.** The frames are spread evenly over the step. One that would come too late is left out, so a slow GPU does not slow the game.

A draw without a match only follows the camera. A thing that jumps, or a camera that cuts, is shown at its new place at once. If few draws match, it is a new scene, and no frames are added.

This is off while the game speed is above normal.

`SOA_FPS_MODE=30`, `60`, `90` or `120` sets it for one run. For tests:

- `SOA_INTERP_LOG=1` or `2` prints statistics.
- `SOA_INTERP_TEST=same` replays the real frame; the result must be identical, pixel for pixel.
- `SOA_INTERP_SHOW=<k>` shows the added frame k in place of the real one.
- `SOA_INTERP_HOLD=1`, with `SOA_HOLD_AT`, stops at the added frames too.

**Not solved:**

- Movement between two steps is a straight line, so fast swings are cut a little short.
- A short jump, less than about an eighth of the screen, can look like a fast movement.
- Textures that scroll by their coordinates, and shapes whose positions the GPU reads from a table, still move 30 times per second.
- Afterimages fade faster, because every frame makes a copy of the screen.
