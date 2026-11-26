<p align="right"><strong>简体中文</strong> · <a href="README.md">English</a></p>

# 工牌字库

SourceHanSansCN-Regular.otf 与 SourceHanSansTW-Regular.otf 来自 Adobe Source Han Sans 2.005R 官方发行包，分别提供 CN 与 TW 字形，采用 SIL Open Font License 1.1，许可文本见 OFL.txt。

设备文本使用 LVGL UTF-8 编码。设备界面统一使用思源黑体。8 px 和 18 px 字库只包含固定工牌/界面字形，分别回退到完整 12 px、16 px 字库；这样动态资料仍可显示，同时避免在小字号和姓名字号重复嵌入整套 CJK 字形。12、14、16 px 字库覆盖可打印 ASCII、GB2312 简体字符、Big5-HKSCS 繁体补充字符和界面文案；网页编辑的中英文资料不会因简繁差异落入小型固定文案子集。Windows 单条命令长度有限，简体/主字形表按每组 5000 字拆为 4 份，TW 补字按每组 350 字拆为 5 份，通过同字号 LVGL fallback 链合并查找。24 px 字库只生成固定大标题用字，并回退至 16 px 全字符集字体。字体为 4 bpp，使用转换器默认压缩。覆盖范围不等同于全部 Unicode：罕用汉字扩展区、其他文字系统和 emoji 不在支持范围内；新增语言/字符前须扩充清单并重新生成。

运行 `python tools/convert_badge_assets.py` 会生成字符清单，简繁集合并在 `badge-ui-symbols.txt`，Big5-HKSCS 繁体补充字符清单在 `badge-ui-traditional-symbols.txt`，CN 缺字但 TW 有字形的补充清单在 `badge-ui-traditional-missing.txt`，两份字库均无字形的码点记录在 `badge-ui-unavailable.txt`。生成器另输出各转换分片。重新生成后运行 `python -m unittest discover -s tests -p test_badge_font_coverage.py` 检查英文、简体和繁体代表字没有从清单漏掉。

在仓库根目录使用 Node.js 20.19.5 与 lv_font_conv 1.5.3 重新生成。固定使用此 Node 版本可避开已观察到的 lv_font_conv 1.5.3 在较新 Node 版本下生成损坏位图的问题：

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
        npm exec --yes --package=lv_font_conv@1.5.3 -- lv_font_conv --font assets/fonts/SourceHanSansCN-Regular.otf --range 0x20-0x7E --symbols $symbols --size $size --bpp 4 --format lvgl --lv-font-name $font --lv-include lvgl.h --output "main/$font.c"
    }
    npm exec --yes --package=node@20.19.5 --package=lv_font_conv@1.5.3 -- lv_font_conv --font assets/fonts/SourceHanSansCN-Regular.otf --range 0x20-0x7E --symbols $symbols --size 24 --bpp 4 --format lvgl --lv-font-name badge_font_24 --lv-include lvgl.h --output main/badge_font_24.c

生成的 C 字库使用 LVGL 压缩位图。应用跟踪的 sdkconfig.defaults 必须启用 CONFIG_LV_USE_FONT_COMPRESSED=y；否则字形查找能成功，但文字像素不会绘制。生成的 C 字库源码会编入应用。项目保留源字体和许可；不要修改托管组件中的 LVGL 字库文件。
