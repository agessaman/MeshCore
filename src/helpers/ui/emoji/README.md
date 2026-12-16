# Emoji labels

With both flags off, the API and assets are excluded.

## Fixed-cell displays

Define `UI_EMOJI_MONO` or `UI_EMOJI_COLOR` to enable `DisplayDriver::printLabel` on ST7789LCD and LGFX. Select a fixed-width font and set the cursor and text color first. The optional second argument limits the label to a number of cells.

Each supported emoji occupies two cells. The renderer centers the 16×16 bitmap in that space and shrinks it for smaller fonts. Monochrome uses 16 rows of 16 bits each, with bit zero on the left. Color uses row-major RGB565 with transparent key `0x0001`. The generator remaps opaque collisions to black, saving 32 bytes per glyph over a separate mask. Color takes priority when both flags are enabled.

For other renderers, pass a UTF-8 byte range to `Emoji::truncate` and iterate the returned prefix with `Emoji::next`. Draw `cluster.ascii` for a negative ID or call `Emoji::draw(id, tint, plot)` for a bitmap. Advance by `cluster.cells()` and append the indicated number of dots. Use `Emoji::measure` for alignment. Unsupported clusters use one question mark. The set uses base code points, so joined sequences use their first base and country flags and keycaps get one placeholder each.

## Monochrome OLEDs

Define `UI_EMOJI_MONO` to use High Contrast glyphs in the current text color. This also applies when both flags are set. With only `UI_EMOJI_COLOR`, each non-ASCII cluster becomes one question mark so the OLED renderer needs no bitmap table.

SSD1306 and SH1106 use 10×10 glyphs, including through AutoDetectDisplay. U8g2 uses 8×8 to fit the tiny status bar. Each glyph has one trailing pixel of spacing. Bits run left to right, low bit first, with padding only at the end of a glyph. The tables cost 1,664 and 1,024 bytes respectively. Each driver links only its own size.

For drivers where `usesPixelLabels()` is true, pass a pixel budget to `printLabel` or omit it to use the remaining line. Use `getLabelWidth` for the full width. The separate ThingPulse `OLEDDisplay` base takes explicit coordinates in `printLabel(x, y, text, pixels)` and uses the current Arial font widths.

`Emoji::measurePixels` and `Emoji::truncatePixels` take a UTF-8 range and a function returning each ASCII character's advance. Supply the emoji advance including spacing as a template argument, or zero for placeholders. For example, use `Emoji::truncatePixels<11>(start, end, pixels, width)` for 10 px glyphs. The returned prefix ends at a cluster boundary and leaves room for up to three dots.

## Regeneration

The generated tables use [Microsoft Fluent Emoji](https://github.com/microsoft/fluentui-emoji) under the [MIT license](LICENSE). The generator pins the source revision and caches downloads in `.scratch/emoji/`. With Python 3.12 and libcairo available, run these commands from the project root.

```sh
python3 -m venv .scratch/emoji/venv
.scratch/emoji/venv/bin/python -m pip install CairoSVG==2.8.2 Pillow==12.1.1
.scratch/emoji/venv/bin/python scripts/generate_emoji.py
```

Use `--source PATH` for a local checkout of the pinned revision. The default sources are Flat and High Contrast SVGs. Use `--style 3D` to generate color from Fluent PNGs. Use `--mono-only '🔥'` to omit a character from color and exercise the monochrome fallback. Each run writes `.scratch/emoji/contact-sheet.png` showing all three styles at 1× and 4×. The OLED comparison in `.scratch/emoji/oled-contact-sheet.png` shows 8, 10, and 12 px masks at 4×.
