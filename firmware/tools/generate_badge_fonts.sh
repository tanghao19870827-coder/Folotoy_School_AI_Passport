#!/usr/bin/env bash
# 重新生成工牌应用的三个 LVGL 字体（Passport OS 风格）。
#
# 关键点：
# 1. 字符集不再只扫源码，而是 assets/fonts/badge-ui-body-symbols.txt ——
#    GB2312 一级/常用二级 + 常见人名 + 聊天语气 + 城市名 + 全角标点的并集（5792 字）。
#    新增文案前先确认该字表的并集覆盖，测试 tests/test_badge_font_coverage.py 会拦住漏字。
# 2. 字号 18 回退到 12、24 回退到 18：高层字体缺字时降级显示，而不是空白。
# 3. 4bpp + LVGL 压缩（与 sdkconfig 的 LV_USE_FONT_COMPRESSED 配套）。
set -euo pipefail
cd "$(dirname "$0")/.."

BODY="assets/fonts/badge-ui-body-symbols.txt"
OTF="assets/fonts/SourceHanSansCN-Regular.otf"
SYMBOLS="$(tr -d '\r\n' < "$BODY")"

gen() {
    local size="$1"
    local fallback="${2:-}"
    local extra=()
    if [[ -n "$fallback" ]]; then extra+=(--lv-fallback "$fallback"); fi
    npm exec --yes --package=node@20.19.5 --package=lv_font_conv@1.5.3 -- lv_font_conv \
        --font "$OTF" --range 0x20-0x7E --symbols "$SYMBOLS" \
        --size "$size" --bpp 4 --format lvgl \
        --lv-font-name "badge_font_${size}" --lv-include lvgl.h \
        "${extra[@]}" --output "main/badge_font_${size}.c"
}

gen 12
gen 18 badge_font_12
gen 24 badge_font_18
echo "regenerated main/badge_font_{12,18,24}.c; fallback: 18->12, 24->18"
