<p align="right"><strong>English</strong> · <a href="README.zh_CN.md">简体中文</a></p>

# Badge Font

SourceHanSansCN-Regular.otf and SourceHanSansTW-Regular.otf are from Adobe Source Han Sans release 2.005R, providing the CN and TW glyph sets. They are licensed under the SIL Open Font License 1.1; see OFL.txt.

Badge text uses LVGL UTF-8. All device UI uses Source Han Sans. The 8 px and 18 px fonts contain fixed profile/UI glyphs and fall back to the complete 12 px and 16 px sets respectively; this keeps dynamic profile text readable without duplicating the full CJK sets at these sizes. The 12, 14, and 16 px fonts cover printable ASCII, GB2312 Simplified Chinese, Big5-HKSCS Traditional Chinese supplements, and UI copy for editable profile fields. Windows command length is limited, so CN glyphs are split into four 5,000-character chunks and TW supplements into five 350-character chunks, linked with same-size LVGL fallbacks. The 24 px font contains fixed large-heading glyphs only and falls back to the complete 16 px font. Fonts use 4 bpp with the converter's default compression. This is not all of Unicode: rare ideograph extensions, other writing systems, and emoji are outside the supported set. Extend the character lists and regenerate before adding those characters.

Run `python tools/convert_badge_assets.py` to generate the character lists. The CN set is `badge-ui-symbols.txt`; the Big5-HKSCS Traditional set is `badge-ui-traditional-symbols.txt`; glyphs missing from CN but available in TW are listed in `badge-ui-traditional-missing.txt`; codepoints unavailable in both are recorded in `badge-ui-unavailable.txt`. The converter also emits the corresponding chunks. Run `python -m unittest discover -s tests -p test_badge_font_coverage.py` after generation to check representative English, Simplified, and Traditional characters are present.

From the repository root, regenerate it with Node.js 20.19.5 and lv_font_conv 1.5.3. The pinned Node runtime avoids the bitmap corruption observed with lv_font_conv 1.5.3 on newer Node releases:

    $parts = 0..3
    foreach ($size in 12, 14, 16) {
        foreach ($part in $parts) {
            $symbols = Get-Content -Raw "assets/fonts/badge-ui-symbols-$part.txt"
            $ascii = if ($part -eq 0) { @('--range', '0x20-0x7E') } else { @() }
        npm exec --yes --package=node@20.19.5 --package=lv_font_conv@1.5.3 -- lv_font_conv --font assets/fonts/SourceHanSansCN-Regular.otf @ascii --symbols $symbols --size $size --bpp 4 --format lvgl --lv-font-name "badge_font_${size}_$part" --lv-include lvgl.h --output "main/badge_font_${size}_$part.c"
        }
        foreach ($part in 0..4) {
            $symbols = Get-Content -Raw "assets/fonts/badge-ui-tw-symbols-$part.txt"
            npm exec --yes --package=node@20.19.5 --package=lv_font_conv@1.5.3 -- lv_font_conv --font assets/fonts/SourceHanSansTW-Regular.otf --symbols $symbols --size $size --bpp 4 --format lvgl --lv-font-name "badge_font_${size}_tw_$part" --lv-include lvgl.h --output "main/badge_font_${size}_tw_$part.c"
        }
    }
    $symbols = Get-Content -Raw assets/fonts/badge-ui-large-symbols.txt
    foreach ($size in 8, 18) {
        $font = "badge_font_$size"
        npm exec --yes --package=node@20.19.5 --package=lv_font_conv@1.5.3 -- lv_font_conv --font assets/fonts/SourceHanSansCN-Regular.otf --range 0x20-0x7E --symbols $symbols --size $size --bpp 4 --format lvgl --lv-font-name $font --lv-include lvgl.h --output "main/$font.c"
    }
    npm exec --yes --package=node@20.19.5 --package=lv_font_conv@1.5.3 -- lv_font_conv --font assets/fonts/SourceHanSansCN-Regular.otf --range 0x20-0x7E --symbols $symbols --size 24 --bpp 4 --format lvgl --lv-font-name badge_font_24 --lv-include lvgl.h --output main/badge_font_24.c

These generated files use compressed LVGL bitmaps. Keep CONFIG_LV_USE_FONT_COMPRESSED=y enabled in the application's tracked sdkconfig defaults; without the decoder, glyph lookup succeeds but text pixels are not rendered. The generated C source is compiled into the application. Keep the source font and license with the project; never edit managed LVGL font files.
