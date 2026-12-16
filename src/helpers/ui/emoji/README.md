# Fixed-cell emoji

Define `UI_EMOJI_MONO` or `UI_EMOJI_COLOR` to enable `DisplayDriver::printLabel` on ST7789LCD and LGFX. Select a fixed-width font and set the cursor and text color first. The optional second argument limits the label to a number of cells. Other drivers forward labels to `print`. With both flags off the API and assets are excluded.

Each supported emoji occupies two cells. The renderer centers the 16×16 bitmap in that space and shrinks it for smaller fonts. Monochrome uses 16 rows of 16 bits each, with bit zero on the left. Color uses row-major RGB565 with transparent key `0x0001`. The generator remaps opaque collisions to black, saving 32 bytes per glyph over a separate mask. Color takes priority when both flags are enabled.

For other renderers, pass a UTF-8 byte range to `Emoji::truncate` and iterate the returned prefix with `Emoji::next`. Draw `cluster.ascii` for a negative ID or call `Emoji::draw(id, tint, plot)` for a bitmap. Advance by `cluster.cells()` and append the indicated number of dots. Use `Emoji::measure` for alignment. Unsupported clusters use one question mark. The set uses base code points, so joined sequences use their first base and country flags and keycaps get one placeholder each.

## Regeneration

The generated tables use [Microsoft Fluent Emoji](https://github.com/microsoft/fluentui-emoji) under the [MIT license](LICENSE). The generator pins the source revision and caches downloads in `.scratch/emoji/`. With Python 3.12 and libcairo available, run these commands from the project root.

```sh
python3 -m venv .scratch/emoji/venv
.scratch/emoji/venv/bin/python -m pip install CairoSVG==2.8.2 Pillow==12.1.1
.scratch/emoji/venv/bin/python scripts/generate_emoji.py
```

Use `--source PATH` for a local checkout of the pinned revision. The default sources are Flat and High Contrast SVGs. Use `--style 3D` to generate color from Fluent PNGs. Use `--mono-only '🔥'` to omit a character from color and exercise the monochrome fallback. Each run writes `.scratch/emoji/contact-sheet.png` showing all three styles at 1× and 4×.
