from pathlib import Path
import re

from PIL import Image, ImageDraw, ImageOps
from fontTools.ttLib import TTFont


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT.parent
ASSETS = (
    ("logo.png", "badge_logo", (240, 66)),
    ("battery.png", "badge_battery", (24, 24)),
    ("wifi.png", "badge_wifi", (24, 24)),
    ("setup.png", "badge_setup", (112, 112)),
    ("热点名称：cityumacau_passport热点密码：12345678修改地址：http192.168.4.1.png", "badge_hotspot_qr", (112, 112)),
)
AVATAR_SIZE = (94, 141)


def rgb565(red, green, blue):
    return ((red >> 3) << 11) | ((green >> 2) << 5) | (blue >> 3)


lines = ['#include "badge_assets.h"', ""]
for filename, symbol, size in ASSETS:
    image = Image.open(SOURCE / filename).convert("RGBA")
    if symbol in {"badge_battery", "badge_wifi"}:
        alpha = image.getchannel("A")
        image = Image.new("RGBA", image.size, (20, 123, 104, 0))
        image.putalpha(alpha)
        image = image.crop(alpha.getbbox())
    image = ImageOps.contain(image, size, Image.Resampling.LANCZOS)
    background = (0, 0, 0, 0) if symbol in {"badge_battery", "badge_wifi"} else (5, 6, 7, 255)
    canvas = Image.new("RGBA", size, background)
    canvas.alpha_composite(image, ((size[0] - image.width) // 2,
                                   (size[1] - image.height) // 2))
    width, height = canvas.size
    values = [rgb565(*pixel[:3]) for pixel in canvas.convert("RGB").get_flattened_data()]
    lines.append(f"static const uint16_t {symbol}_pixels[] = {{")
    for start in range(0, len(values), 12):
        chunk = values[start:start + 12]
        lines.append("    " + ", ".join(f"0x{v:04X}" for v in chunk) + ",")
    lines.append("};")
    lines.extend((
        f"const lv_image_dsc_t {symbol} = {{",
        "    .header = {",
        "        .magic = LV_IMAGE_HEADER_MAGIC,",
        "        .cf = LV_COLOR_FORMAT_NATIVE,",
        f"        .w = {width}, .h = {height}, .stride = {width * 2},",
        "    },",
        f"    .data_size = sizeof({symbol}_pixels),",
        f"    .data = (const uint8_t *){symbol}_pixels,",
        "};",
        "",
    ))

avatar = Image.new("RGBA", AVATAR_SIZE, (12, 20, 23, 255))
draw = ImageDraw.Draw(avatar)
draw.ellipse((31, 22, 63, 54), fill=(111, 178, 167, 255))
draw.rounded_rectangle((19, 61, 75, 132), radius=22,
                        fill=(44, 116, 108, 255))
width, height = avatar.size
values = [rgb565(*pixel[:3]) for pixel in avatar.convert("RGB").get_flattened_data()]
lines.append("static const uint16_t badge_avatar_pixels[] = {")
for start in range(0, len(values), 12):
    lines.append("    " + ", ".join(f"0x{v:04X}" for v in values[start:start + 12]) + ",")
lines.extend((
    "};",
    "const lv_image_dsc_t badge_avatar = {",
    "    .header = {",
    "        .magic = LV_IMAGE_HEADER_MAGIC,",
    "        .cf = LV_COLOR_FORMAT_NATIVE,",
    f"        .w = {width}, .h = {height}, .stride = {width * 2},",
    "    },",
    "    .data_size = sizeof(badge_avatar_pixels),",
    "    .data = (const uint8_t *)badge_avatar_pixels,",
    "};",
    "",
))

(ROOT / "main" / "badge_assets.c").write_text(chr(10).join(lines) + chr(10), encoding="utf-8")
ui_source = (ROOT / "main" / "badge_app.c").read_text(encoding="utf-8")
profile_defaults = "示例姓名城市研究中心城市研究员探索城市让生活更美好"
gb2312 = set()
for lead in range(0xA1, 0xF8):
    for trail in range(0xA1, 0xFF):
        try:
            gb2312.add(bytes((lead, trail)).decode("gb2312"))
        except UnicodeDecodeError:
            pass
ui_symbols = set(re.findall(r"[^\x00-\x7f]", ui_source + profile_defaults))
ui_symbols.update(chr(codepoint) for codepoint in range(0x20, 0x7F))
traditional = set()
for lead in range(0x81, 0xFF):
    for trail in range(0x40, 0xFF):
        try:
            decoded = bytes((lead, trail)).decode("big5hkscs")
        except UnicodeDecodeError:
            continue
        if len(decoded) == 1:
            traditional.add(decoded)
traditional -= gb2312
traditional_symbols = "".join(sorted(traditional))
(ROOT / "assets" / "fonts" / "badge-ui-traditional-symbols.txt").write_text(
    traditional_symbols, encoding="utf-8"
)
cn_font = TTFont(ASSET_FONT_CN := ROOT / "assets" / "fonts" / "SourceHanSansCN-Regular.otf")
tw_font = TTFont(ASSET_FONT_TW := ROOT / "assets" / "fonts" / "SourceHanSansTW-Regular.otf")
cn_cmap = set().union(*(set(table.cmap) for table in cn_font["cmap"].tables))
tw_cmap = set().union(*(set(table.cmap) for table in tw_font["cmap"].tables))
requested = gb2312 | traditional | ui_symbols
symbols = "".join(sorted(c for c in requested if ord(c) in cn_cmap))
tw_symbols = "".join(sorted(c for c in requested
                           if ord(c) not in cn_cmap and ord(c) in tw_cmap))
unavailable = sorted(ord(c) for c in requested if ord(c) not in cn_cmap and ord(c) not in tw_cmap)
(ROOT / "assets" / "fonts" / "badge-ui-symbols.txt").write_text(
    symbols, encoding="utf-8"
)
(ROOT / "assets" / "fonts" / "badge-ui-traditional-missing.txt").write_text(
    tw_symbols, encoding="utf-8"
)
(ROOT / "assets" / "fonts" / "badge-ui-unavailable.txt").write_text(
    "".join(chr(cp) for cp in unavailable), encoding="utf-8"
)
for prefix, content, chunk_size in (("badge-ui-symbols", symbols, 5000),
                                    ("badge-ui-tw-symbols", tw_symbols, 350)):
    chunks = [content[index:index + chunk_size]
              for index in range(0, len(content), chunk_size)]
    for index, chunk in enumerate(chunks):
        (ROOT / "assets" / "fonts" / f"{prefix}-{index}.txt").write_text(
            chunk, encoding="utf-8"
        )
large_symbols = "".join(sorted(ui_symbols))
(ROOT / "assets" / "fonts" / "badge-ui-large-symbols.txt").write_text(
    large_symbols, encoding="utf-8"
)
