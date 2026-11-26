"""字形门禁：所有 UI 字符串字面量都必须被正文字体覆盖。

与 Passport OS 的 tests/check_fonts.py 同一思路，但做成会失败的门禁：
- 只扫描字符串字面量（注释里的生僻字不算），避免误报；
- 同一条断言同时守住"字表改了但没重生成字体"这个最常见的漏字来源。
"""

from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[1]
MAIN = ROOT / "main"
UNION = ROOT / "assets" / "fonts" / "badge-ui-body-symbols.txt"
FONTS = {size: MAIN / f"badge_font_{size}.c" for size in (12, 18, 24)}
SYM_FONT = MAIN / "badge_font_sym_24.c"
# 天气图标走专用符号字模（badge_font_sym_24），不进正文字集。
WX_SYMBOLS = set("\u2600\u2601\u2602\u2744\u26a1")


def glyphs_of(path: Path) -> set:
    text = path.read_text(encoding="utf-8", errors="ignore")
    return {chr(int(code, 16)) for code in
            re.findall(r"/\* U\+([0-9A-Fa-f]{4,6})", text)}


def string_literals(path: Path):
    text = path.read_text(encoding="utf-8", errors="ignore")
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    text = re.sub(r"//[^\n]*", " ", text)
    return re.findall(r'"((?:[^"\\]|\\.)*)"', text)


class BadgeFontGate(unittest.TestCase):
    def test_every_ui_literal_is_covered_by_body_font(self):
        glyphs = glyphs_of(FONTS[12])
        missing = {}
        for source in sorted(MAIN.glob("*.c")):
            if source.name.startswith("badge_font_"):
                continue
            for literal in string_literals(source):
                for char in literal:
                    if ord(char) > 0x7F and char not in WX_SYMBOLS and char not in glyphs:
                        missing.setdefault(char, set()).add(source.name)
        detail = {char: sorted(files) for char, files in missing.items()}
        self.assertFalse(detail, f"UI 文本缺少字形: {detail}")

    def test_union_symbols_are_in_the_generated_font(self):
        wanted = {c for c in UNION.read_text(encoding="utf-8") if c.strip()}
        self.assertLessEqual(wanted, glyphs_of(FONTS[12]))

    def test_weather_symbols_have_a_dedicated_font(self):
        glyphs = glyphs_of(SYM_FONT)
        self.assertLessEqual(WX_SYMBOLS, glyphs)

    def test_fallback_chain_is_18_to_12_and_24_to_18(self):
        self.assertIn("&badge_font_12", FONTS[18].read_text(encoding="utf-8", errors="ignore"))
        self.assertIn("&badge_font_18", FONTS[24].read_text(encoding="utf-8", errors="ignore"))
        self.assertNotIn("fallback", FONTS[12].read_text(encoding="utf-8", errors="ignore")[:4000])

    def test_fonts_are_compressed(self):
        for size, path in FONTS.items():
            text = path.read_text(encoding="utf-8", errors="ignore")
            self.assertIn(".bitmap_format = 1", text, f"badge_font_{size} 未压缩")


if __name__ == "__main__":
    unittest.main()