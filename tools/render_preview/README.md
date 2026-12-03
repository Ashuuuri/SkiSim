# Render preview

Builds the server's `render.c` and `game.c` on a laptop and saves frames as
PNG, so you can check drawing changes without flashing a Pico.

```sh
tools/render_preview/build.sh            # frames go to tools/render_preview/out/
```

It runs the real game with a scripted rider (menu, start, S-turns) and saves
a few moments of the run. For each moment it writes two files:

- `NAME.png`: the exact pixels, in the 16 colours the VGA DAC makes.
- `NAME_seen.png`: each pixel averaged with its neighbours, closer to how
  the mixed-colour patterns look on a monitor from a normal distance.

The colours are estimated from the resistor DAC (red and blue 330 ohm, green
470 + 330 ohm, into a 75 ohm monitor input), so a real monitor will differ a
little. Needs a C compiler and macOS `sips` (for PNG conversion).
