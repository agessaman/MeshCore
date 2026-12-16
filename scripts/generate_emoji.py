#!/usr/bin/env python3
"""Generate the MeshCore Fluent Emoji tables with Python 3.12.

Install CairoSVG==2.8.2 and Pillow==12.1.1 in a venv with libcairo available.
Run scripts/generate_emoji.py [--style 3D] [--source /path/to/fluentui-emoji].
Without --source, cache only the required files from the pinned revision.
"""

import argparse
from io import BytesIO
from pathlib import Path
from urllib.parse import quote
from urllib.request import urlopen

import cairosvg
from PIL import Image, ImageDraw

REV = "1ffb34c752ecf5d402f04cfb4b392c77f57c54bc"
ROOT = Path(__file__).resolve().parents[1]
WORK = ROOT / ".scratch" / "emoji"
OUT = ROOT / "src/helpers/ui/emoji"
STYLES = ("Flat", "3D", "High Contrast")
HANDS = "👋👍👎👌✌🤞🤟🤘🤙👊✊👏🙏💪"
GLYPHS = """\
🙉 Hear-no-evil monkey
🙈 See-no-evil monkey
🙊 Speak-no-evil monkey
📡 Satellite antenna
📶 Antenna bars
🛰 Satellite
🔋 Battery
☀ Sun
⚡ High voltage
🏔 Snow-capped mountain
⛰ Mountain
🌲 Evergreen tree
🏠 House
🚗 Automobile
🚚 Delivery truck
⛵ Sailboat
🚀 Rocket
🐺 Wolf
🦊 Fox
🐻 Bear
🐝 Honeybee
🦅 Eagle
🐧 Penguin
🐢 Turtle
🐙 Octopus
🍕 Pizza
☕ Hot beverage
🍺 Beer mug
❤ Red heart
⭐ Star
🔥 Fire
💀 Skull
👻 Ghost
🤖 Robot
👽 Alien
🎃 Jack-o-lantern
🌈 Rainbow
🌊 Water wave
🌙 Crescent moon
⛈ Cloud with lightning and rain
🎄 Christmas tree
😀 Grinning face
😁 Beaming face with smiling eyes
😂 Face with tears of joy
🤣 Rolling on the floor laughing
😃 Grinning face with big eyes
😄 Grinning face with smiling eyes
😅 Grinning face with sweat
😆 Grinning squinting face
😉 Winking face
😊 Smiling face with smiling eyes
😇 Smiling face with halo
🙂 Slightly smiling face
🙃 Upside-down face
😍 Smiling face with heart-eyes
😘 Face blowing a kiss
😎 Smiling face with sunglasses
🤓 Nerd face
🥳 Partying face
🤔 Thinking face
😐 Neutral face
😴 Sleeping face
😢 Crying face
😭 Loudly crying face
😡 Pouting face
😈 Smiling face with horns
🤠 Cowboy hat face
👋 Waving hand
👍 Thumbs up
👎 Thumbs down
👌 Ok hand
✌ Victory hand
🤞 Crossed fingers
🤟 Love-you gesture
🤘 Sign of the horns
🤙 Call me hand
👊 Oncoming fist
✊ Raised fist
👏 Clapping hands
🙏 Folded hands
💪 Flexed biceps
👀 Eyes
🧠 Brain
💚 Green heart
💙 Blue heart
💜 Purple heart
🖤 Black heart
💯 Hundred points
💥 Collision
💡 Light bulb
🎉 Party popper
✨ Sparkles
✅ Check mark button
❌ Cross mark
⚠ Warning
⛔ No entry
❓ Red question mark
❗ Red exclamation mark
🔴 Red circle
🟢 Green circle
🔵 Blue circle
🔒 Locked
🔑 Key
📻 Radio
📱 Mobile phone
💻 Laptop
🖥 Desktop computer
📍 Round pushpin
🌍 Globe showing europe-africa
🌎 Globe showing americas
🌏 Globe showing asia-australia
☁ Cloud
❄ Snowflake
🌵 Cactus
🍄 Mushroom
🌻 Sunflower
🐶 Dog face
🐱 Cat face
🐼 Panda
🐸 Frog
🐉 Dragon
🦉 Owl
🦋 Butterfly
🚲 Bicycle
✈ Airplane
🛸 Flying saucer
⛺ Tent
🏕 Camping
"""


def read(source, path):
    file = (source or WORK / REV) / path
    if not source and not file.exists():
        url = f"https://raw.githubusercontent.com/microsoft/fluentui-emoji/{REV}/{quote(path)}"
        with urlopen(url, timeout=45) as response:
            data = response.read()
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_bytes(data)
    return file.read_bytes()


def raster(source, char, name, style, side=16):
    folder = "Default/" if char in HANDS else ""
    stem = (name + " " + style + (" default" if folder else "")).lower().replace(" ", "_")
    ext = "png" if style == "3D" else "svg"
    data = read(source, f"assets/{name}/{folder}{style}/{stem}.{ext}")
    if ext == "svg":
        data = cairosvg.svg2png(bytestring=data, output_width=128, output_height=128)
    image = Image.open(BytesIO(data)).convert("RGBA")
    if side == 16:
        image = image.resize((side, side), Image.Resampling.LANCZOS)
    else:
        ink = image.crop(image.getbbox())
        ink.thumbnail((side, side), Image.Resampling.LANCZOS, reducing_gap=None)
        image = Image.new("RGBA", (side, side))
        image.paste(ink, ((side - ink.width) // 2, (side - ink.height) // 2))
    pixels = []
    for r, g, b, a in image.get_flattened_data():
        if style == "High Contrast":
            pixels.append(0xffff if a >= 112 else 1)
        else:
            rgb = (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3)
            pixels.append(1 if a < 128 else (0 if rgb == 1 else rgb))
    if all(p == 1 for p in pixels):
        raise ValueError(f"Empty {style} glyph for {name}")
    return pixels


def sheet(rows):
    image = Image.new("RGB", (3 * 8 * 70, 2 * 30 + 16 * 90), "#121b2c")
    draw = ImageDraw.Draw(image)
    for col, style in enumerate(STYLES):
        left = col * 560
        for scale, top in ((1, 0), (4, 345)):
            draw.text((left + 6, top + 5), f"{style}   {scale}x", fill="white", font_size=16)
            for i, (_, styles) in enumerate(rows):
                icon = Image.new("RGBA", (16, 16))
                icon.putdata([(p >> 11 << 3, (p >> 5 & 63) << 2, (p & 31) << 3,
                               0 if p == 1 else 255) for p in styles[style]])
                size = 16 * scale
                icon = icon.resize((size, size), Image.Resampling.NEAREST)
                x = left + i % 8 * 70 + (70 - size) // 2
                y = top + 30 + i // 8 * (20 if scale == 1 else 70)
                image.paste(icon, (x, y), icon)
    image.save(WORK / "contact-sheet.png")


def table(name, ctype, values, columns, width):
    lines = [f"  static const {ctype} {name}[] = {{"]
    for i in range(0, len(values), columns):
        lines.append("    " + ", ".join(f"0x{x:0{width}x}" for x in values[i:i+columns]) + ",")
    return "\n".join(lines + ["  };"])


def header(name, body):
    notice = "// Generated by scripts/generate_emoji.py from Microsoft Fluent Emoji (MIT, see LICENSE).\n"
    (OUT / name).write_text(notice + "#pragma once\n\n#include <stdint.h>\n\nnamespace Emoji {\n" +
                            body + "}  // namespace Emoji\n", encoding="utf-8")


def oled(source, names):
    preview = Image.new("L", (16 * 54, 3 * 460))
    draw = ImageDraw.Draw(preview)
    for row, side in enumerate((8, 10, 12)):
        top = row * 460
        draw.text((4, top + 4), f"High Contrast   {side} x {side}   (4x)", fill=255, font_size=16)
        stride = (side * side + 7) // 8
        data = []
        for i, (char, name) in enumerate(sorted(names)):
            mask = raster(source, char, name, "High Contrast", side)
            icon = Image.new("L", (side, side))
            icon.putdata([255 if p != 1 else 0 for p in mask])
            preview.paste(icon.resize((side * 4, side * 4), Image.Resampling.NEAREST),
                          (i % 16 * 54 + 3, top + 26 + i // 16 * 54))
            bits = sum((p != 1) << j for j, p in enumerate(mask))
            data.extend(bits.to_bytes(stride, "little"))
        if side in (8, 10):
            header(f"Mono{side}.h", f"""inline const uint8_t* monoGlyph{side}(int id) {{
{table("bits", "uint8_t", data, stride, 2)}
  return bits + id * {stride};
}}
""")
    preview.save(WORK / "oled-contact-sheet.png")


def generate(rows, style, mono_only):
    points = [ord(char) for char, _ in rows]
    header("Index.h", f"""constexpr int glyphCount = {len(rows)};
inline uint32_t codepoint(int id) {{
{table("points", "uint32_t", points, 8, 5)}
  return points[id];
}}
""")
    mono, color, offsets = [], [], []
    for char, styles in rows:
        mask = styles["High Contrast"]
        for i in range(0, 256, 16):
            mono.append(sum((p != 1) << j for j, p in enumerate(mask[i:i+16])))
        if char in mono_only:
            offsets.append(255)
        else:
            offsets.append(len(color) // 256)
            color.extend(styles[style])
    header("Mono.h", f"""inline const uint16_t* monoGlyph(int id) {{
{table("rows", "uint16_t", mono, 8, 4)}
  return rows + id * 16;
}}
""")
    mapping = ""
    if 255 in offsets:
        mapping = table("offsets", "uint8_t", offsets, 16, 2) + """
  id = offsets[id];
  if (id == 255) return nullptr;
"""
    header("Color.h", f"""// {style} RGB565, with 0x0001 reserved for transparent pixels.
inline const uint16_t* colorGlyph(int id) {{
{mapping}{table("pixels", "uint16_t", color, 16, 4)}
  return pixels + id * 256;
}}
""")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path)
    parser.add_argument("--style", choices=STYLES[:2], default="Flat")
    parser.add_argument("--mono-only", default="", help="Characters to omit from the color table")
    args = parser.parse_args()
    WORK.mkdir(parents=True, exist_ok=True)
    OUT.mkdir(parents=True, exist_ok=True)
    names = [line.split(" ", 1) for line in GLYPHS.splitlines()]
    if len(dict(names)) != len(names) or len(names) > 255:
        parser.error("Expected at most 255 unique glyphs")
    if not set(args.mono_only) < set(dict(names)):
        parser.error("Expected a proper subset of the curated characters")
    rows = [(char, {s: raster(args.source, char, name, s) for s in STYLES}) for char, name in names]
    (OUT / "LICENSE").write_bytes(read(args.source, "LICENSE"))
    generate(sorted(rows), args.style, args.mono_only)
    sheet(rows)
    oled(args.source, names)


if __name__ == "__main__":
    main()
