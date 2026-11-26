#include "badge_assets.h"
#include "badge_navigation.h"
#include "badge_pc.h"
#include "badge_wallet.h"
#include "badge_ble_policy.h"
#include "token_ble.h"
#include "token_pairing.h"
#include "badge_portal.h"
#include "bsp_button.h"
#include "bsp_battery.h"
#include "bsp_display.h"
#include "bsp_i2c.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "esp_sntp.h"
#include "nvs.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lvgl.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *TAG = "badge";
enum { INPUT_QUEUE_DEPTH = 8, SETTING_COUNT = 6, SETTING_VISIBLE = 4,
       TOKEN_RECENT_DAYS = 7, VIBE_ITEM_COUNT = 4 };
typedef struct { bsp_btn_t button; bsp_btn_ev_t event; } input_event_t;
#define INPUT_REFRESH ((bsp_btn_ev_t)(BSP_BTN_RELEASE + 1))
static QueueHandle_t s_input_queue;
static lv_obj_t *s_screen, *s_page_label, *s_content, *s_footer;
static lv_obj_t *s_clock_label;
static lv_obj_t *s_battery_label, *s_battery_icon, *s_wifi_icon, *s_bluetooth_icon;
static lv_font_t s_font_12, s_font_18, s_font_24, s_font_sym_24;
static badge_nav_t s_nav;
static bool s_portal_ready;
static volatile bool s_battery_ready;
static esp_err_t s_portal_err;
static bool s_ui_ready;
static bool s_screen_dimmed;
static unsigned s_selected_setting;
static uint8_t s_volume = 50, s_brightness = 100, s_auto_off = 5;
static bool s_wifi_enabled = true, s_ble_enabled = true;
static bool s_ble_started, s_ble_start_pending, s_token_worker_started;
static bool s_weather_worker_started;
static bool s_settings_network;
static unsigned s_vibe_item;
static bool s_vibe_subpage;
static int s_token_source = -1;
static lv_obj_t *s_pc_readout, *s_pc_chart;
static lv_chart_series_t *s_pc_cpu, *s_pc_ram, *s_pc_gpu, *s_pc_vram;
static lv_obj_t *s_token_connect, *s_token_sum, *s_token_stats;
static lv_obj_t *s_ble_headline, *s_ble_page_icon;
static lv_obj_t *s_token_bars, *s_token_bar_max;
static lv_obj_t *s_wallet_status, *s_wallet_balance, *s_wallet_detail;
static lv_obj_t *s_wallet_provider, *s_wallet_models;
static uint64_t s_token_recent[TOKEN_RECENT_DAYS];
static uint64_t s_token_recent_max;
static int32_t s_graph_cpu[BADGE_PC_SAMPLES], s_graph_ram[BADGE_PC_SAMPLES];
static int32_t s_graph_gpu[BADGE_PC_SAMPLES], s_graph_vram[BADGE_PC_SAMPLES];
static uint32_t s_token_sequence;
static bool s_token_drawn;
static void build_page(void);
static int64_t s_last_input_us;
static char s_clock_cache[8];
static int s_batt_cache = -999;
static int s_link_cache = -1;
static void update_pair_status(void);
static void open_pairing_if_needed(void);
static char s_weather_location[48];
static char s_weather_result[56] = "-- C  |  WX --";
static bool s_weather_ready;
static bool s_weather_attempted;
static char s_wx_city[24];
static char s_wx_type[24];
static char s_wx_temp[24];
static char s_wx_air[24];
static char s_wx_feel[24] = "体感温度--";
static char s_wx_wind[24];
static char s_wx_humidity[24];
static char s_wx_uv[24] = "紫外线指数--";
static char s_wx_symbol[8];
static lv_image_dsc_t s_avatar_image;
static bool start_ble_service(bool advertise);
static void schedule_ble_start(void);
static void start_weather_worker(void);
static void log_startup_health(const char *stage);
static void build_vibe_page(void);
static const char *const MENU_TITLES[BADGE_FEATURE_COUNT] = {
    [BADGE_FEATURE_VIBE] = "Vibe 仪表盘", [BADGE_FEATURE_WEATHER] = "天气",
    [BADGE_FEATURE_SETTINGS] = "设置",
};

enum { STATUS_ICON_BLUETOOTH, STATUS_ICON_WIFI, STATUS_ICON_BATTERY,
       STATUS_ICON_COUNT, STATUS_ICON_GRID = 24, STATUS_ICON_CELL = 2 };

/*
 * Each glyph is a small monochrome bitmap. Drawing every marked cell as a
 * 2x2 rectangle keeps the edges crisp on the 240x320 panel and gives all
 * three indicators the same visual weight.
 */
static const char *const STATUS_ICON_PIXELS[STATUS_ICON_COUNT][11] = {
    [STATUS_ICON_BLUETOOTH] = {
        "....#......",
        "....##.....",
        "....#.#....",
        "....#..#...",
        "....###....",
        "....#..#...",
        "....#.#....",
        "....##.....",
        "....#......",
        "...........",
        "...........",
    },
    [STATUS_ICON_WIFI] = {
        "...........",
        "...#####...",
        "..#.....#..",
        ".#.......#.",
        "#.........#",
        "...........",
        "...#####...",
        "....###....",
        ".....#.....",
        "...........",
        "...........",
    },
    [STATUS_ICON_BATTERY] = {
        "#########..",
        "#.......#..",
        "#.#####.#.#",
        "#.#####.#.#",
        "#.#####.#.#",
        "#.......#..",
        "#########..",
        "...........",
        "...........",
        "...........",
        "...........",
    },
};
static const uint8_t STATUS_ICON_WIDTH[STATUS_ICON_COUNT] = {11, 11, 11};
static const uint8_t STATUS_ICON_HEIGHT[STATUS_ICON_COUNT] = {9, 9, 7};

static void status_icon_draw(lv_event_t *event)
{
    const uintptr_t kind = (uintptr_t)lv_event_get_user_data(event);
    if (kind >= STATUS_ICON_COUNT) return;
    lv_obj_t *obj = lv_event_get_current_target(event);
    lv_layer_t *layer = lv_event_get_layer(event);
    if (!obj || !layer) return;

    lv_area_t bounds;
    lv_obj_get_coords(obj, &bounds);
    const int width = STATUS_ICON_WIDTH[kind];
    const int height = STATUS_ICON_HEIGHT[kind];
    const int offset_x = (lv_area_get_width(&bounds) - width * STATUS_ICON_CELL) / 2;
    const int offset_y = (lv_area_get_height(&bounds) - height * STATUS_ICON_CELL) / 2;
    const uint32_t colors[STATUS_ICON_COUNT] = {0x73C6B6, 0x73C6B6, 0x73C6B6};
    lv_draw_rect_dsc_t rect;
    lv_draw_rect_dsc_init(&rect);
    rect.bg_color = lv_color_hex(colors[kind]);
    rect.bg_opa = LV_OPA_COVER;
    rect.border_width = 0;
    rect.radius = 0;

    for (int y = 0; y < height; ++y) {
        const char *row = STATUS_ICON_PIXELS[kind][y];
        for (int x = 0; x < width; ++x) {
            if (row[x] != '#') continue;
            const int left = bounds.x1 + offset_x + x * STATUS_ICON_CELL;
            const int top = bounds.y1 + offset_y + y * STATUS_ICON_CELL;
            lv_area_t pixel = {left, top, left + STATUS_ICON_CELL - 1,
                               top + STATUS_ICON_CELL - 1};
            lv_draw_rect(layer, &rect, &pixel);
        }
    }
}

static lv_obj_t *create_status_icon(unsigned kind, int x, int y)
{
    if (kind >= STATUS_ICON_COUNT) return NULL;
    lv_obj_t *icon = lv_obj_create(s_content);
    if (!icon) return NULL;
    lv_obj_remove_style_all(icon);
    lv_obj_set_size(icon, STATUS_ICON_GRID, STATUS_ICON_GRID);
    lv_obj_set_pos(icon, x, y);
    lv_obj_set_style_bg_opa(icon, LV_OPA_TRANSP, 0);
    lv_obj_add_event_cb(icon, status_icon_draw, LV_EVENT_DRAW_MAIN,
                        (void *)(uintptr_t)kind);
    return icon;
}

static void settings_load(void)
{
    nvs_handle_t nvs;
    if (nvs_open("badge_ui", NVS_READONLY, &nvs) != ESP_OK) return;
    (void)nvs_get_u8(nvs, "volume", &s_volume);
    (void)nvs_get_u8(nvs, "brightness", &s_brightness);
    (void)nvs_get_u8(nvs, "auto_off", &s_auto_off);
    uint8_t wifi = 1;
    (void)nvs_get_u8(nvs, "wifi", &wifi);
    s_wifi_enabled = wifi != 0;
    uint8_t ble = 1;
    (void)nvs_get_u8(nvs, "ble", &ble);
    s_ble_enabled = ble != 0;
    nvs_close(nvs);
    if (s_volume > 100) s_volume = 50;
    if (s_brightness < 20 || s_brightness > 100) s_brightness = 100;
    if (s_auto_off > 6) s_auto_off = 5;
}

static void settings_save(void)
{
    nvs_handle_t nvs;
    if (nvs_open("badge_ui", NVS_READWRITE, &nvs) != ESP_OK) return;
    (void)nvs_set_u8(nvs, "volume", s_volume);
    (void)nvs_set_u8(nvs, "brightness", s_brightness);
    (void)nvs_set_u8(nvs, "auto_off", s_auto_off);
    (void)nvs_set_u8(nvs, "wifi", s_wifi_enabled ? 1 : 0);
    (void)nvs_set_u8(nvs, "ble", s_ble_enabled ? 1 : 0);
    (void)nvs_commit(nvs);
    nvs_close(nvs);
}

/* Copy read-only generated font descriptors and provide a title fallback. */
static void init_fonts(void)
{
    s_font_12 = badge_font_12;
    s_font_18 = badge_font_18;
    s_font_24 = badge_font_24;
    s_font_sym_24 = badge_font_sym_24;
}

static lv_obj_t *make_label(lv_obj_t *parent, const char *text, int size,
                            uint32_t color, lv_text_align_t align)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_width(label, 216);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    const lv_font_t *font = size <= 12 ? &s_font_12
                            : size <= 18 ? &s_font_18 : &s_font_24;
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(label, align, 0);
    lv_obj_set_style_text_line_space(label, 2, 0);
    return label;
}

static void add_profile_text(const char *text, int size, uint32_t color,
                             lv_text_align_t align, int x, int y, int w, int h)
{
    lv_obj_t *label = make_label(s_content, text, size, color, align);
    lv_obj_set_width(label, w);
    lv_obj_set_height(label, h);
    lv_obj_set_style_pad_all(label, 0, 0);
    lv_obj_set_style_text_line_space(label, 0, 0);
    lv_obj_set_pos(label, x, y);
}

static lv_obj_t *add_profile_image(const lv_image_dsc_t *image, int w, int h,
                                   int x, int y)
{
    lv_obj_t *obj = lv_image_create(s_content);
    lv_image_set_src(obj, image);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_pos(obj, x, y);
    return obj;
}

static void add_profile_rule(int y)
{
    lv_obj_t *rule = lv_obj_create(s_content);
    lv_obj_remove_style_all(rule);
    lv_obj_set_size(rule, 240, 2);
    lv_obj_set_pos(rule, 0, y);
    lv_obj_set_style_bg_color(rule, lv_color_hex(0x147B68), 0);
    lv_obj_set_style_bg_opa(rule, LV_OPA_COVER, 0);
}

static void update_clock(lv_timer_t *timer)
{
    (void)timer;
    // 熄屏时不产生任何 LVGL 失效：只保留背光/超时判断。
    if (s_screen_dimmed) return;
    if (s_clock_label) {
        const time_t now = time(NULL);
        struct tm local;
        char text[6] = "--:--";
        if (now > 1704067200 && localtime_r(&now, &local))
            (void)strftime(text, sizeof(text), "%H:%M", &local);
        // 分钟没变就不 set_text，避免每秒一次无意义的整对象重绘。
        if (strcmp(text, s_clock_cache) != 0) {
            (void)strlcpy(s_clock_cache, text, sizeof(s_clock_cache));
            lv_label_set_text(s_clock_label, text);
        }
    }
    const uint32_t off_seconds[] = { 0, 60, 120, 300, 600, 15, 30 };
    if (!s_screen_dimmed && off_seconds[s_auto_off] > 0 &&
        esp_timer_get_time() - s_last_input_us >=
            (int64_t)off_seconds[s_auto_off] * 1000000) {
        bsp_display_backlight(0);
        s_screen_dimmed = true;
    }
}

static void battery_task(void *arg)
{
    (void)arg;
    for (;;) {
        esp_err_t err = bsp_battery_init();
        if (err == ESP_OK) {
            s_battery_ready = true;
            ESP_LOGI(TAG, "Battery gauge ready");
            break;
        }
        ESP_LOGW(TAG, "Battery gauge init failed; retrying: %s",
                 esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(15000));
    }
    vTaskDelete(NULL);
}

static void update_indicators(lv_timer_t *timer)
{
    (void)timer;
    if (s_screen_dimmed) return;
    if (s_battery_label) {
        const int percent = s_battery_ready ? bsp_battery_soc() : -1;
        if (percent != s_batt_cache) {
            s_batt_cache = percent;
            if (percent >= 0) lv_label_set_text_fmt(s_battery_label, "%d%%", percent);
            else lv_label_set_text(s_battery_label, "--%");
        }
    }
    if (s_bluetooth_icon) {
        if (token_ble_link() == 2) lv_obj_remove_flag(s_bluetooth_icon, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_bluetooth_icon, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_wifi_icon) {
        bool linked = false;
        badge_portal_get_weather_place(NULL, 0, &linked);
        const int want = linked ? 1 : 0;
        if (want != s_link_cache) {
            s_link_cache = want;
            if (linked) lv_obj_clear_flag(s_wifi_icon, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(s_wifi_icon, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void build_status_bar(void)
{
    add_profile_rule(282);
    s_clock_label = make_label(s_content, "--:--", 20, 0xFFFFFF, LV_TEXT_ALIGN_LEFT);
    lv_obj_set_width(s_clock_label, 92);
    lv_obj_set_height(s_clock_label, 24);
    lv_obj_set_style_pad_all(s_clock_label, 0, 0);
    lv_obj_set_pos(s_clock_label, 12, 283);
    s_bluetooth_icon = create_status_icon(STATUS_ICON_BLUETOOTH, 100, 283);
    s_wifi_icon = create_status_icon(STATUS_ICON_WIFI, 128, 283);
    s_battery_icon = create_status_icon(STATUS_ICON_BATTERY, 156, 283);
    s_battery_label = make_label(s_content, "--%", 16, 0xFFFFFF, LV_TEXT_ALIGN_LEFT);
    lv_obj_set_width(s_battery_label, 44);
    lv_obj_set_height(s_battery_label, 24);
    lv_obj_set_style_pad_all(s_battery_label, 0, 0);
    lv_obj_set_pos(s_battery_label, 186, 287);
    s_clock_cache[0] = '\0';
    s_batt_cache = -999;
    s_link_cache = -1;
    update_clock(NULL);
    update_indicators(NULL);
}

static void add_profile_affiliation(const char *text, int y)
{
    const int width = 232;
    lv_point_t text_size;
    lv_text_get_size(&text_size, text, &s_font_18, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    const int size = text_size.x <= width && text_size.y <= s_font_18.line_height ? 18 : 12;
    lv_obj_t *label = make_label(s_content, text, size, 0xD0D0D0, LV_TEXT_ALIGN_CENTER);
    lv_obj_set_size(label, width, 22);
    lv_obj_set_style_pad_all(label, 0, 0);
    lv_obj_set_style_text_line_space(label, 0, 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_pos(label, 4, y + (size == 12 ? 4 : 0));
}

static void build_profile_page(void)
{
    badge_profile_t profile;
    badge_portal_get_profile(&profile);
    if (badge_portal_has_avatar()) {
        s_avatar_image.header.cf = LV_COLOR_FORMAT_NATIVE;
        s_avatar_image.header.w = BADGE_AVATAR_WIDTH;
        s_avatar_image.header.h = BADGE_AVATAR_HEIGHT;
        s_avatar_image.header.stride = BADGE_AVATAR_WIDTH * 2;
        s_avatar_image.data_size = BADGE_AVATAR_BYTES;
        s_avatar_image.data = badge_portal_avatar();
    }
    lv_obj_add_flag(s_page_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_footer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_layout(s_screen, LV_LAYOUT_NONE);
    lv_obj_set_style_pad_all(s_screen, 0, 0);
    lv_obj_set_pos(s_content, 0, 0);
    lv_obj_set_size(s_content, 240, 320);
    lv_obj_set_layout(s_content, LV_LAYOUT_NONE);

    if (badge_portal_has_logo()) {
        lv_obj_t *logo = lv_image_create(s_content);
        lv_image_set_src(logo, BADGE_LOGO_LVGL_PATH);
        lv_obj_set_size(logo, BADGE_LOGO_WIDTH, BADGE_LOGO_HEIGHT);
        lv_obj_set_pos(logo, 0, 5);
    } else add_profile_image(&badge_logo, 240, 66, 0, 5);
    add_profile_rule(77);

    add_profile_image(&s_avatar_image, 90, 120, 8, 92);
    add_profile_text(profile.name, 24, 0xFFFFFF, LV_TEXT_ALIGN_LEFT,
                     104, 84, 128, 29);
    add_profile_text(profile.english, 18, 0xBFC7C9, LV_TEXT_ALIGN_LEFT,
                     104, 114, 128, 21);
    add_profile_text(profile.id, 12, 0xD0D0D0, LV_TEXT_ALIGN_LEFT,
                     104, 137, 128, 16);
    add_profile_text(profile.phone, 12, 0xFFFFFF, LV_TEXT_ALIGN_LEFT,
                     104, 156, 128, 16);
    add_profile_text(profile.email, 12, 0xFFFFFF, LV_TEXT_ALIGN_LEFT,
                     104, 174, 128, 26);
    add_profile_affiliation(profile.institute, 212);
    add_profile_affiliation(profile.degree, 236);
    add_profile_text("长按下键进应用 · 长按上键进名片", 12, 0x626262,
                     LV_TEXT_ALIGN_CENTER, 10, 260, 220, 18);
    build_status_bar();
}

static void build_setup_page(void)
{
    lv_obj_add_flag(s_page_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_footer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_layout(s_screen, LV_LAYOUT_NONE);
    lv_obj_set_style_pad_all(s_screen, 0, 0);
    lv_obj_set_pos(s_content, 0, 0);
    lv_obj_set_size(s_content, 240, 320);
    lv_obj_set_layout(s_content, LV_LAYOUT_NONE);
    add_profile_text("网络设置工牌", 22, 0xFFFFFF, LV_TEXT_ALIGN_CENTER,
                     12, 10, 216, 30);
    (void)add_profile_image(&badge_hotspot_qr, 96, 96, 72, 44);
    add_profile_text("热点名称  cityumacau_passport", 12, 0xFFFFFF,
                     LV_TEXT_ALIGN_CENTER, 8, 148, 224, 20);
    add_profile_text("热点密码  12345678", 12, 0xFFFFFF,
                     LV_TEXT_ALIGN_CENTER, 8, 170, 224, 20);
    add_profile_text("修改地址  http://192.168.4.1", 12, 0x73C6B6,
                     LV_TEXT_ALIGN_CENTER, 8, 192, 224, 20);
    add_profile_text("连接热点后完成资料、头像和 Wi-Fi 设置", 11,
                     0xB9C5C8, LV_TEXT_ALIGN_CENTER, 8, 220, 224, 26);
    char portal_state[72];
    if (s_portal_ready) {
        strlcpy(portal_state, "保存资料并连接 Wi-Fi 后进入主页", sizeof(portal_state));
    } else if (s_portal_err != ESP_OK) {
        // 直接显示错误码：热点起不来时不用连串口也能定位是哪一步失败。
        snprintf(portal_state, sizeof(portal_state), "热点启动失败 0x%X，请重启设备",
                 (unsigned)s_portal_err);
    } else {
        strlcpy(portal_state, "热点启动失败，请重启设备", sizeof(portal_state));
    }
    add_profile_text(portal_state,
                     11, s_portal_ready ? 0x849297 : 0xF0C674,
                     LV_TEXT_ALIGN_CENTER, 8, 250, 224, 20);
    build_status_bar();
}

/* 应用图标用几何块绘制：不占 flash、不依赖位图，也不会出现字形缺失。 */
static void icon_block(lv_obj_t *parent, int x, int y, int w, int h,
                       uint32_t color, bool round)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_set_size(o, w, h);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_radius(o, round ? LV_RADIUS_CIRCLE : 0, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
}

static void menu_icon(lv_obj_t *parent, unsigned index, int x, int y)
{
    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_set_size(box, 72, 72);
    lv_obj_set_pos(box, x, y);
    lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_style_pad_all(box, 0, 0);
    switch (index) {
    case BADGE_FEATURE_VIBE: /* Connected telemetry dashboard. */
        icon_block(box, 6, 28, 60, 5, 0xFFFFFF, false);
        icon_block(box, 16, 16, 5, 29, 0x73C6B6, false);
        icon_block(box, 33, 9, 5, 36, 0x73C6B6, false);
        icon_block(box, 50, 22, 5, 23, 0x73C6B6, false);
        break;
    case BADGE_FEATURE_SETTINGS: /* Settings sliders. */
        icon_block(box, 6, 16, 60, 6, 0xFFFFFF, false);
        icon_block(box, 38, 11, 14, 16, 0x73C6B6, false);
        icon_block(box, 6, 33, 60, 6, 0xFFFFFF, false);
        icon_block(box, 18, 28, 14, 16, 0x73C6B6, false);
        icon_block(box, 6, 50, 60, 6, 0xFFFFFF, false);
        icon_block(box, 46, 45, 14, 16, 0x73C6B6, false);
        break;
    default: /* 天气：太阳 */
        icon_block(box, 22, 22, 28, 28, 0xF0C674, true);
        icon_block(box, 34, 2, 4, 12, 0xF0C674, false);
        icon_block(box, 34, 58, 4, 12, 0xF0C674, false);
        icon_block(box, 2, 34, 12, 4, 0xF0C674, false);
        icon_block(box, 58, 34, 12, 4, 0xF0C674, false);
        break;
    }
}

static void build_menu_page(void)
{
    lv_obj_add_flag(s_page_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_footer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_layout(s_screen, LV_LAYOUT_NONE);
    lv_obj_set_style_pad_all(s_screen, 0, 0);
    lv_obj_set_pos(s_content, 0, 0);
    lv_obj_set_size(s_content, 240, 320);
    lv_obj_set_layout(s_content, LV_LAYOUT_NONE);
    const unsigned sel = s_nav.selected_menu % BADGE_FEATURE_COUNT;
    add_profile_text("应用", 24, 0xFFFFFF, LV_TEXT_ALIGN_CENTER,
                     12, 8, 216, 30);
    menu_icon(s_content, sel, 84, 66);
    add_profile_text(MENU_TITLES[sel], 24, 0x73C6B6, LV_TEXT_ALIGN_CENTER,
                     8, 152, 224, 32);
    for (unsigned i = 0; i < BADGE_FEATURE_COUNT; ++i) {
        icon_block(s_content, 91 + (int)i * 13, 240,
                   6, 6, i == sel ? 0x73C6B6 : 0x3A4548, true);
    }
    add_profile_text("短按进入  上下切换  长按返回", 12, 0xB9C5C8,
                     LV_TEXT_ALIGN_CENTER, 8, 258, 224, 18);
    build_status_bar();
}

static void build_network_page(void)
{
    lv_obj_add_flag(s_page_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_footer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_layout(s_screen, LV_LAYOUT_NONE);
    lv_obj_set_style_pad_all(s_screen, 0, 0);
    lv_obj_set_pos(s_content, 0, 0);
    lv_obj_set_size(s_content, 240, 320);
    lv_obj_set_layout(s_content, LV_LAYOUT_NONE);
    add_profile_text("网络设置工牌", 20, 0xFFFFFF, LV_TEXT_ALIGN_CENTER,
                     8, 5, 224, 30);
    add_profile_text("连接热点后，在浏览器打开地址修改。", 11, 0xD0D0D0,
                     LV_TEXT_ALIGN_CENTER, 8, 39, 224, 24);
    add_profile_text("热点名称：cityumacau_passport", 11, 0xFFFFFF,
                     LV_TEXT_ALIGN_LEFT, 10, 69, 220, 20);
    add_profile_text("热点密码：12345678", 12, 0xFFFFFF,
                     LV_TEXT_ALIGN_LEFT, 10, 93, 220, 20);
    add_profile_text("修改地址：http://192.168.4.1", 11, 0xFFFFFF,
                     LV_TEXT_ALIGN_LEFT, 10, 117, 220, 20);
    add_profile_text("网页可修改资料、名片与校徽。", 11,
                     0x73C6B6, LV_TEXT_ALIGN_CENTER, 8, 142, 224, 22);
    add_profile_text(s_portal_ready ? "请在 Wi-Fi 列表中连接以上热点" : "热点启动失败，请重启设备",
                     10, s_portal_ready ? 0xA9B8BB : 0xF0C674,
                     LV_TEXT_ALIGN_CENTER, 8, 174, 224, 24);
    build_status_bar();
}

static void build_settings_page(void)
{
    lv_obj_add_flag(s_page_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_footer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_layout(s_screen, LV_LAYOUT_NONE);
    lv_obj_set_style_pad_all(s_screen, 0, 0);
    lv_obj_set_pos(s_content, 0, 0);
    lv_obj_set_size(s_content, 240, 320);
    lv_obj_set_layout(s_content, LV_LAYOUT_NONE);
    static const char *const labels[SETTING_COUNT] = {
        "音量", "屏幕亮度", "自动熄屏", "无线网络", "蓝牙", "网络配置"
    };
    const uint32_t off_seconds[] = { 0, 60, 120, 300, 600, 15, 30 };
    char value[SETTING_COUNT][24];
    (void)snprintf(value[0], sizeof(value[0]), "%u%%", s_volume);
    (void)snprintf(value[1], sizeof(value[1]), "%u%%", s_brightness);
    if (!s_auto_off) strcpy(value[2], "关闭");
    else if (off_seconds[s_auto_off] < 60)
        (void)snprintf(value[2], sizeof(value[2]), "%u 秒",
                       (unsigned)off_seconds[s_auto_off]);
    else
        (void)snprintf(value[2], sizeof(value[2]), "%u 分钟",
                       (unsigned)(off_seconds[s_auto_off] / 60));
    strcpy(value[3], s_wifi_enabled ? "开启" : "关闭");
    strcpy(value[4], !s_ble_enabled ? "关闭" : !s_ble_started ? "未启动" : "开启");
    strcpy(value[5], "进入");
    add_profile_text("设置", 22, 0xFFFFFF, LV_TEXT_ALIGN_CENTER,
                     12, 12, 216, 30);
    const unsigned first = s_selected_setting < SETTING_VISIBLE ? 0 :
        s_selected_setting - SETTING_VISIBLE + 1;
    for (unsigned i = first; i < first + SETTING_VISIBLE; ++i) {
        char row[56];
        (void)snprintf(row, sizeof(row), "%s%s: %s",
                       i == s_selected_setting ? "> " : "  ", labels[i], value[i]);
        add_profile_text(row, 14, i == s_selected_setting ? 0x73C6B6 : 0xFFFFFF,
                         LV_TEXT_ALIGN_LEFT, 18, 61 + (int)(i-first) * 43, 204, 28);
    }
    add_profile_text("上下选择  短按确认修改", 12, 0xB9C5C8,
                     LV_TEXT_ALIGN_CENTER, 8, 236, 224, 20);
    add_profile_text("长按确认返回功能菜单", 12, 0x849297,
                     LV_TEXT_ALIGN_CENTER, 8, 256, 224, 18);
    build_status_bar();
}

static void build_weather_page(void)
{
    lv_obj_add_flag(s_page_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_footer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_layout(s_screen, LV_LAYOUT_NONE);
    lv_obj_set_style_pad_all(s_screen, 0, 0);
    lv_obj_set_pos(s_content, 0, 0);
    lv_obj_set_size(s_content, 240, 320);
    lv_obj_set_layout(s_content, LV_LAYOUT_NONE);

    add_profile_text("天气", 24, 0xFFFFFF, LV_TEXT_ALIGN_CENTER,
                     12, 6, 216, 30);
    bool connected = false;
    badge_portal_get_weather_place(s_weather_location, sizeof(s_weather_location), &connected);
    if (!s_weather_location[0]) {
        add_profile_text("常驻地点尚未设置", 15, 0x73C6B6,
                         LV_TEXT_ALIGN_CENTER, 12, 102, 216, 28);
        add_profile_text("连接工牌热点，访问 192.168.4.1", 12,
                         0xD0D0D0, LV_TEXT_ALIGN_CENTER, 12, 154, 216, 26);
        add_profile_text("设置 Wi-Fi 与常驻地点后获取天气", 11, 0x849297,
                         LV_TEXT_ALIGN_CENTER, 12, 190, 216, 24);
        build_status_bar();
        return;
    }

    add_profile_text(s_weather_location, 18, 0x73C6B6,
                     LV_TEXT_ALIGN_CENTER, 12, 36, 216, 22);
    if (s_weather_ready) {
        add_profile_text(s_wx_type, 18, 0xFFFFFF, LV_TEXT_ALIGN_CENTER,
                         8, 58, 160, 26);
        lv_obj_t *sym = lv_label_create(s_content);
        lv_label_set_text(sym, s_wx_symbol);
        lv_obj_set_style_text_font(sym, &s_font_sym_24, 0);
        lv_obj_set_style_text_color(sym, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_pos(sym, 172, 54);

        add_profile_text(s_wx_temp, 18, 0xFFFFFF, LV_TEXT_ALIGN_CENTER,
                         12, 90, 216, 24);
        add_profile_text(s_wx_air, 12, 0xD0D0D0, LV_TEXT_ALIGN_CENTER,
                         12, 116, 216, 18);
        add_profile_text(s_wx_feel, 12, 0xD0D0D0, LV_TEXT_ALIGN_CENTER,
                         12, 134, 216, 18);
        add_profile_text(s_wx_wind, 12, 0xD0D0D0, LV_TEXT_ALIGN_CENTER,
                         12, 152, 216, 18);
        add_profile_text(s_wx_humidity, 12, 0xD0D0D0, LV_TEXT_ALIGN_CENTER,
                         12, 170, 216, 18);
        add_profile_text(s_wx_uv, 12, 0xD0D0D0, LV_TEXT_ALIGN_CENTER,
                         12, 188, 216, 18);
    } else {
        const char *status = s_weather_attempted ? "天气获取失败，稍后重试"
                                                  : "正在获取天气…";
        add_profile_text(connected ? status : "Wi-Fi 未连接",
                         18, 0xFFFFFF, LV_TEXT_ALIGN_CENTER, 12, 90, 216, 26);
    }
    build_status_bar();
}

typedef struct { char *data; size_t length; size_t capacity; } http_buffer_t;

static esp_err_t weather_http_event(esp_http_client_event_t *event)
{
    http_buffer_t *buffer = event->user_data;
    if (event->event_id == HTTP_EVENT_ON_DATA && buffer && event->data_len > 0) {
        size_t count = (size_t)event->data_len;
        if (count > buffer->capacity - buffer->length - 1) {
            ESP_LOGW(TAG, "Weather response exceeded %u-byte buffer",
                     (unsigned)buffer->capacity);
            return ESP_FAIL;
        }
        memcpy(buffer->data + buffer->length, event->data, count);
        buffer->length += count;
        buffer->data[buffer->length] = '\0';
    }
    return ESP_OK;
}

static bool weather_get_json(const char *stage, const char *url,
                             char *response, size_t capacity)
{
    http_buffer_t buffer = { response, 0, capacity };
    esp_http_client_config_t config = {
        .url = url,
        .event_handler = weather_http_event,
        .user_data = &buffer,
        .timeout_ms = 8000,
        .buffer_size = 1024,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return false;
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (err != ESP_OK || status < 200 || status >= 300 || buffer.length == 0) {
        ESP_LOGW(TAG, "Weather %s request failed: err=%s http=%d bytes=%u",
                 stage, esp_err_to_name(err), status, (unsigned)buffer.length);
        return false;
    }
    return true;
}

static const char *weather_city_code(const char *place)
{
    static const struct { const char *name; const char *code; } CITIES[] = {
        {"澳门", "101330101"}, {"香港", "101320101"}, {"广州", "101280101"},
        {"深圳", "101280601"}, {"北京", "101010100"}, {"上海", "101020100"},
    };
    for (size_t i = 0; i < sizeof(CITIES) / sizeof(CITIES[0]); ++i) {
        if (strcmp(place, CITIES[i].name) == 0) return CITIES[i].code;
    }
    return "101330101";
}

static const char *weather_city_en(const char *place)
{
    static const struct { const char *name; const char *en; } CITIES[] = {
        {"澳门", "Macau"}, {"香港", "Hong%20Kong"}, {"广州", "Guangzhou"},
        {"深圳", "Shenzhen"}, {"北京", "Beijing"}, {"上海", "Shanghai"},
    };
    for (size_t i = 0; i < sizeof(CITIES) / sizeof(CITIES[0]); ++i) {
        if (strcmp(place, CITIES[i].name) == 0) return CITIES[i].en;
    }
    return "Macau";
}

static const char *weather_symbol(const char *type)
{
    if (strstr(type, "雪")) return "❄";
    if (strstr(type, "雷")) return "⚡";
    if (strstr(type, "雨")) return "☂";
    if (strstr(type, "晴")) return "☀";
    return "☁";
}

static int weather_temp_number(const char *s)
{
    if (!s) return 0;
    for (; *s; ++s) {
        if (*s >= '0' && *s <= '9') return atoi(s);
    }
    return 0;
}

static void weather_fetch_extra(const char *place)
{
    strlcpy(s_wx_feel, "体感温度--", sizeof(s_wx_feel));
    strlcpy(s_wx_uv, "紫外线指数--", sizeof(s_wx_uv));

    char url[160];
    (void)snprintf(url, sizeof(url), "https://wttr.in/%s?format=j1",
                   weather_city_en(place));
    static char response[4096];
    if (!weather_get_json("wttr", url, response, sizeof(response))) return;

    cJSON *root = cJSON_Parse(response);
    if (!root) return;
    cJSON *cc = cJSON_GetObjectItemCaseSensitive(root, "current_condition");
    cJSON *c0 = cJSON_IsArray(cc) ? cJSON_GetArrayItem(cc, 0) : NULL;
    cJSON *feels = c0 ? cJSON_GetObjectItemCaseSensitive(c0, "FeelsLikeC") : NULL;
    cJSON *uv = c0 ? cJSON_GetObjectItemCaseSensitive(c0, "uvIndex") : NULL;
    if (cJSON_IsString(feels))
        (void)snprintf(s_wx_feel, sizeof(s_wx_feel), "体感温度%s℃",
                       feels->valuestring);
    if (cJSON_IsString(uv))
        (void)snprintf(s_wx_uv, sizeof(s_wx_uv), "紫外线指数%s级",
                       uv->valuestring);
    cJSON_Delete(root);
}

static bool weather_fetch(const char *place)
{
    const char *code = weather_city_code(place);
    char url[160];
    (void)snprintf(url, sizeof(url),
        "http://t.weather.itboy.net/api/weather/city/%s", code);
    static char response[5120];
    if (!weather_get_json("weather", url, response, sizeof(response))) return false;

    cJSON *root = cJSON_Parse(response);
    if (!root) {
        ESP_LOGW(TAG, "Weather response was not valid JSON");
        return false;
    }
    cJSON *city_info = cJSON_GetObjectItemCaseSensitive(root, "cityInfo");
    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    cJSON *city = city_info ? cJSON_GetObjectItemCaseSensitive(city_info, "city") : NULL;
    cJSON *forecast = data ? cJSON_GetObjectItemCaseSensitive(data, "forecast") : NULL;
    cJSON *first = cJSON_IsArray(forecast) ? cJSON_GetArrayItem(forecast, 0) : NULL;
    cJSON *type = first ? cJSON_GetObjectItemCaseSensitive(first, "type") : NULL;
    cJSON *high = first ? cJSON_GetObjectItemCaseSensitive(first, "high") : NULL;
    cJSON *low = first ? cJSON_GetObjectItemCaseSensitive(first, "low") : NULL;
    cJSON *fx = first ? cJSON_GetObjectItemCaseSensitive(first, "fx") : NULL;
    cJSON *fl = first ? cJSON_GetObjectItemCaseSensitive(first, "fl") : NULL;
    cJSON *quality = data ? cJSON_GetObjectItemCaseSensitive(data, "quality") : NULL;
    cJSON *shidu = data ? cJSON_GetObjectItemCaseSensitive(data, "shidu") : NULL;

    bool ok = cJSON_IsString(type);
    if (ok) {
        if (cJSON_IsString(city)) strlcpy(s_wx_city, city->valuestring, sizeof(s_wx_city));
        else strlcpy(s_wx_city, place, sizeof(s_wx_city));
        strlcpy(s_wx_type, type->valuestring, sizeof(s_wx_type));
        strlcpy(s_wx_symbol, weather_symbol(type->valuestring), sizeof(s_wx_symbol));

        int hi = weather_temp_number(cJSON_IsString(high) ? high->valuestring : NULL);
        int lo = weather_temp_number(cJSON_IsString(low) ? low->valuestring : NULL);
        (void)snprintf(s_wx_temp, sizeof(s_wx_temp), "%d℃~%d℃", lo, hi);

        (void)snprintf(s_wx_air, sizeof(s_wx_air), "空气质量%s",
                       cJSON_IsString(quality) ? quality->valuestring : "--");
        (void)snprintf(s_wx_wind, sizeof(s_wx_wind), "%s%s",
                       cJSON_IsString(fx) ? fx->valuestring : "--",
                       cJSON_IsString(fl) ? fl->valuestring : "");
        (void)snprintf(s_wx_humidity, sizeof(s_wx_humidity), "相对湿度%s",
                       cJSON_IsString(shidu) ? shidu->valuestring : "--");

        (void)snprintf(s_weather_result, sizeof(s_weather_result), "%s%s  %s",
                       s_wx_type, s_wx_symbol, s_wx_temp);
        weather_fetch_extra(place);
        ESP_LOGI(TAG, "Weather updated for %s: %s %s", place,
                 s_wx_type, s_wx_temp);
    }
    cJSON_Delete(root);
    return ok;
}

static void weather_task(void *arg)
{
    (void)arg;
    char last_success_place[sizeof(s_weather_location)] = "";
    int64_t last_success_us = 0;
    int64_t last_attempt_us = 0;
    bool sntp_started = false;
    bool was_connected = false;
    bool place_wait_logged = false;
    for (;;) {
        char place[sizeof(s_weather_location)];
        bool connected = false;
        badge_portal_get_weather_place(place, sizeof(place), &connected);
        const int64_t now = esp_timer_get_time();
        if (connected && !sntp_started) {
            esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
            esp_sntp_setservername(0, "ntp.aliyun.com");
            esp_sntp_setservername(1, "cn.pool.ntp.org");
            esp_sntp_init();
            sntp_started = true;
            ESP_LOGI(TAG, "System time synchronization started");
        }
        if (connected && !was_connected) {
            last_success_us = 0;
            last_attempt_us = 0;
        }
        if (connected && place[0]) {
            const bool place_changed = strcmp(place, last_success_place) != 0;
            const bool hourly_refresh = last_success_us == 0 ||
                                        now - last_success_us >= 3600000000LL;
            const bool retry_due = last_attempt_us == 0 ||
                                   now - last_attempt_us >= 60000000LL;
            if (retry_due && (place_changed || hourly_refresh || !s_weather_ready)) {
                last_attempt_us = now;
                s_weather_attempted = true;
                if (weather_fetch(place)) {
                    s_weather_ready = true;
                    last_success_us = now;
                    strlcpy(last_success_place, place, sizeof(last_success_place));
                }
                badge_portal_set_weather_status(
                    s_weather_ready ? s_weather_result :
                    (s_weather_attempted ? "获取失败，正在重试" : "等待天气"),
                    s_weather_ready);
                UBaseType_t stack_words = uxTaskGetStackHighWaterMark(NULL);
                size_t free_bytes = heap_caps_get_free_size(MALLOC_CAP_8BIT);
                size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
                ESP_LOGI(TAG, "Weather health: free=%u largest=%u stack_margin=%u words",
                         (unsigned)free_bytes, (unsigned)largest, (unsigned)stack_words);
                if (largest < 12 * 1024 || stack_words < 512)
                    ESP_LOGW(TAG, "Low weather memory/stack margin after weather refresh");
                if (s_input_queue) {
                    const input_event_t refresh = { .button = BSP_BTN_OK, .event = INPUT_REFRESH };
                    (void)xQueueSend(s_input_queue, &refresh, 0);
                }
            }
        } else if (connected && !place[0] && !place_wait_logged) {
            ESP_LOGW(TAG, "Wi-Fi connected; choose a weather location in the setup page");
            place_wait_logged = true;
        }
        was_connected = connected;
        for (unsigned i = 0; i < 6; ++i) {
            vTaskDelay(pdMS_TO_TICKS(5000));
            if (i == 5) break;
            badge_portal_get_weather_place(NULL, 0, &connected);
        }
    }
}

static void build_qr_page(void)
{
    lv_obj_add_flag(s_page_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_footer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_layout(s_screen, LV_LAYOUT_NONE);
    lv_obj_set_style_pad_all(s_screen, 0, 0);
    lv_obj_set_pos(s_content, 0, 0);
    lv_obj_set_size(s_content, 240, 320);
    lv_obj_set_layout(s_content, LV_LAYOUT_NONE);
    if (badge_portal_has_qr()) {
        lv_obj_t *image = lv_image_create(s_content);
        lv_image_set_src(image, BADGE_QR_LVGL_PATH);
        lv_obj_set_size(image, BADGE_QR_WIDTH, BADGE_QR_HEIGHT);
        lv_obj_set_pos(image, 0, 0);
    } else {
        add_profile_text("尚未上传二维码", 15, 0xF0C674,
                         LV_TEXT_ALIGN_CENTER, 12, 130, 216, 30);
        add_profile_text("连接热点后访问 192.168.4.1 上传",
                         11, 0x849297, LV_TEXT_ALIGN_CENTER, 8, 235, 224, 24);
    }
}

static lv_obj_t *dashboard_label(int x, int y, int width, int height, int size, uint32_t color)
{
    lv_obj_t *label = make_label(s_content, "", size, color, LV_TEXT_ALIGN_LEFT);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_size(label, width, height);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    return label;
}

static void dashboard_layout(const char *title)
{
    lv_obj_add_flag(s_page_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_footer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(s_content, 0, 0);
    lv_obj_set_size(s_content, 240, 320);
    lv_obj_set_layout(s_content, LV_LAYOUT_NONE);
    add_profile_text(title, 22, 0xFFFFFF, LV_TEXT_ALIGN_CENTER, 8, 9, 224, 28);
    build_status_bar();
}

static void update_pc(void)
{
    badge_pc_snapshot_t pc;
    badge_pc_snapshot(&pc);
    char text[256];
    if (!pc.live) {
        snprintf(text, sizeof(text), "%s", s_ble_enabled ? "等候电脑发送数据" : "蓝牙已关闭");
    } else {
        char gpu[8] = "--", vram[8] = "--", disk[8] = "--";
        if (pc.gpu != 255) snprintf(gpu, sizeof(gpu), "%u%%", pc.gpu);
        if (pc.disk != 255) snprintf(disk, sizeof(disk), "%u%%", pc.disk);
        if (pc.vram != 255) snprintf(vram, sizeof(vram), "%u%%", pc.vram);
        snprintf(text, sizeof(text), "CPU %u%%       GPU %s\n内存 %u%%     磁盘 %s\n显存 %s",
                 pc.cpu, gpu, pc.ram, disk, vram);
    }
    if (strcmp(lv_label_get_text(s_pc_readout), text)) lv_label_set_text(s_pc_readout, text);
    bool redraw = false;
    int32_t *cpu = lv_chart_get_y_array(s_pc_chart, s_pc_cpu);
    int32_t *ram = lv_chart_get_y_array(s_pc_chart, s_pc_ram);
    int32_t *gpu = lv_chart_get_y_array(s_pc_chart, s_pc_gpu);
    int32_t *vram = lv_chart_get_y_array(s_pc_chart, s_pc_vram);
    for (unsigned i = 0; i < BADGE_PC_SAMPLES; ++i) {
        int sample = (int)i - (BADGE_PC_SAMPLES - (int)pc.count);
        int32_t c = pc.live && sample >= 0 ? pc.cpu_history[sample] : LV_CHART_POINT_NONE;
        int32_t r = pc.live && sample >= 0 ? pc.ram_history[sample] : LV_CHART_POINT_NONE;
        int32_t g = pc.live && sample >= 0 && pc.gpu_history[sample] != 255
            ? pc.gpu_history[sample] : LV_CHART_POINT_NONE;
        int32_t v = pc.live && sample >= 0 && pc.vram_history[sample] != 255
            ? pc.vram_history[sample] : LV_CHART_POINT_NONE;
        redraw |= cpu[i] != c || ram[i] != r || gpu[i] != g || vram[i] != v;
        cpu[i] = c; ram[i] = r; gpu[i] = g; vram[i] = v;
    }
    if (redraw) lv_chart_refresh(s_pc_chart);
}

static void build_pc_page(void)
{
    dashboard_layout("电脑性能");
    open_pairing_if_needed();
    s_pc_readout = dashboard_label(12, 49, 216, 75, 14, 0xFFFFFF);
    add_profile_text("CPU", 10, 0x73C6B6, LV_TEXT_ALIGN_LEFT, 12, 130, 42, 18);
    add_profile_text("内存", 10, 0x70AFFF, LV_TEXT_ALIGN_LEFT, 63, 130, 42, 18);
    add_profile_text("GPU", 10, 0xF0C674, LV_TEXT_ALIGN_LEFT, 114, 130, 42, 18);
    add_profile_text("显存", 10, 0xA58BCE, LV_TEXT_ALIGN_LEFT, 165, 130, 42, 18);
    s_pc_chart = lv_chart_create(s_content);
    lv_obj_set_pos(s_pc_chart, 12, 151);
    lv_obj_set_size(s_pc_chart, 216, 91);
    lv_obj_set_style_bg_color(s_pc_chart, lv_color_hex(0x101719), 0);
    lv_obj_set_style_line_color(s_pc_chart, lv_color_hex(0x2D3E42), LV_PART_MAIN);
    lv_obj_set_style_size(s_pc_chart, 0, 0, LV_PART_INDICATOR);
    lv_chart_set_point_count(s_pc_chart, BADGE_PC_SAMPLES);
    lv_chart_set_range(s_pc_chart, LV_CHART_AXIS_PRIMARY_Y, 0, 100);
    lv_chart_set_div_line_count(s_pc_chart, 5, 0);
    s_pc_cpu = lv_chart_add_series(s_pc_chart, lv_color_hex(0x73C6B6), LV_CHART_AXIS_PRIMARY_Y);
    s_pc_ram = lv_chart_add_series(s_pc_chart, lv_color_hex(0x70AFFF), LV_CHART_AXIS_PRIMARY_Y);
    s_pc_gpu = lv_chart_add_series(s_pc_chart, lv_color_hex(0xF0C674), LV_CHART_AXIS_PRIMARY_Y);
    s_pc_vram = lv_chart_add_series(s_pc_chart, lv_color_hex(0xA58BCE), LV_CHART_AXIS_PRIMARY_Y);
    if (!s_pc_cpu || !s_pc_ram || !s_pc_gpu || !s_pc_vram) { s_pc_readout = NULL; return; }
    lv_chart_set_ext_y_array(s_pc_chart, s_pc_cpu, s_graph_cpu);
    lv_chart_set_ext_y_array(s_pc_chart, s_pc_ram, s_graph_ram);
    lv_chart_set_ext_y_array(s_pc_chart, s_pc_gpu, s_graph_gpu);
    lv_chart_set_ext_y_array(s_pc_chart, s_pc_vram, s_graph_vram);
    add_profile_text("确认键配对 · 长按返回", 12, 0x849297, LV_TEXT_ALIGN_CENTER, 6, 259, 228, 18);
    s_token_connect = dashboard_label(12, 244, 216, 16, 12, 0x73C6B6);
    update_pair_status();
    update_pc();
}

static void token_bars_draw(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_current_target(event), &box);
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_draw_rect_dsc_t draw;
    lv_draw_rect_dsc_init(&draw);
    draw.bg_opa = LV_OPA_COVER;
    draw.radius = 1;
    const int width = lv_area_get_width(&box);
    const int height = lv_area_get_height(&box);
    const int gap = 8;
    const int bar_width = (width - gap * (TOKEN_RECENT_DAYS - 1)) / TOKEN_RECENT_DAYS;
    const int baseline = box.y2 - 12;
    const int usable = height - 24;
    for (unsigned i = 0; i < TOKEN_RECENT_DAYS; ++i) {
        const uint64_t value = s_token_recent[i];
        int bar_height = s_token_recent_max && value
            ? (int)(((uint64_t)usable * value + s_token_recent_max / 2) /
                    s_token_recent_max)
            : 1;
        if (bar_height < 1) bar_height = 1;
        if (bar_height > usable) bar_height = usable;
        const int x = box.x1 + (int)i * (bar_width + gap);
        lv_area_t bar = {x, baseline - bar_height, x + bar_width - 1, baseline};
        draw.bg_color = lv_color_hex(i == TOKEN_RECENT_DAYS - 1 ? 0x73C6B6 : 0x3D7667);
        lv_draw_rect(layer, &draw, &bar);
    }
    lv_area_t rule = {box.x1, baseline + 2, box.x2, baseline + 2};
    draw.bg_color = lv_color_hex(0x2D3E42);
    draw.radius = 0;
    lv_draw_rect(layer, &draw, &rule);
}

static lv_obj_t *dashboard_bars(int y)
{
    lv_obj_t *obj = lv_obj_create(s_content);
    lv_obj_remove_style_all(obj);
    lv_obj_set_pos(obj, 12, y);
    lv_obj_set_size(obj, 216, 76);
    lv_obj_add_event_cb(obj, token_bars_draw, LV_EVENT_DRAW_MAIN, NULL);
    return obj;
}

static void update_pair_status(void)
{
    open_pairing_if_needed();
    const unsigned code = token_ble_passkey();
    if (s_ble_headline) {
        const char *headline = !s_ble_enabled ? "蓝牙已关闭" :
                               !s_ble_started ? "蓝牙未启动" :
                               !token_ble_ready() ? "蓝牙启动中" : "蓝牙已开启";
        if (strcmp(lv_label_get_text(s_ble_headline), headline))
            lv_label_set_text(s_ble_headline, headline);
    }
    if (s_ble_page_icon) {
        if (s_ble_enabled && s_ble_started && token_ble_ready())
            lv_obj_clear_flag(s_ble_page_icon, LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_add_flag(s_ble_page_icon, LV_OBJ_FLAG_HIDDEN);
    }
    char pairing[64];
    if (!s_ble_enabled) strcpy(pairing, "请在设置中开启蓝牙");
    else if (!s_ble_started) strcpy(pairing, "内存不足时请重启 · 短按重试");
    else if (!token_ble_ready()) strcpy(pairing, "蓝牙启动中，请稍候");
    else if (token_ble_link() == 2) strcpy(pairing, "蓝牙已连接");
    else if (code != TOKEN_NO_PASSKEY) snprintf(pairing, sizeof(pairing), "电脑配对码：%06u", code);
    else strcpy(pairing, "等待电脑连接 · 短按确认刷新配对码");
    if (strcmp(lv_label_get_text(s_token_connect), pairing)) lv_label_set_text(s_token_connect, pairing);
}

static void open_pairing_if_needed(void)
{
    if (s_ble_enabled && s_ble_started && token_ble_ready() && token_ble_link() != 2 &&
        token_ble_passkey() == TOKEN_NO_PASSKEY)
        token_ble_pair_window();
}

static void update_token(void)
{
    const bool synced = token_ble_has_data();
    const token_snapshot_t *data = token_ble_snapshot();
    update_pair_status();
    if (s_token_drawn && s_token_sequence == data->sequence) return;
    memset(s_token_recent, 0, sizeof(s_token_recent));
    s_token_recent_max = 0;
    if (!synced) {
        lv_label_set_text(s_token_sum, "等待首次同步");
        lv_label_set_text(s_token_stats, "打开电脑伴侣程序后进行配对");
        lv_label_set_text(s_token_bar_max, "近7日最高 -- Token");
    } else {
        char total[26], peak[26];
        uint64_t max = s_token_source < 0 ? data->peak : data->sources[s_token_source].peak;
        unsigned streak = s_token_source < 0 ? data->current : data->sources[s_token_source].current;
        token_format(token_total(data, s_token_source), total, sizeof(total));
        token_format(max, peak, sizeof(peak));
        lv_label_set_text_fmt(s_token_sum, "累计 %s", total);
        if (s_token_source >= 0 && data->sources[s_token_source].status != TOKEN_LIVE) {
            uint8_t status = data->sources[s_token_source].status;
            lv_label_set_text(s_token_stats, status == TOKEN_UNSUPPORTED ? "暂不支持该工具" :
                status == TOKEN_ERROR ? "采集异常" : "没有采集记录");
        } else lv_label_set_text_fmt(s_token_stats, "单日峰值 %s  ·  连续 %u 天", peak, streak);
        for (unsigned i = 0; i < TOKEN_RECENT_DAYS; ++i) {
            s_token_recent[i] = token_day(data, s_token_source,
                                          TOKEN_DAYS - TOKEN_RECENT_DAYS + i);
            if (s_token_recent[i] > s_token_recent_max)
                s_token_recent_max = s_token_recent[i];
        }
        char recent_peak[26];
        token_format(s_token_recent_max, recent_peak, sizeof(recent_peak));
        lv_label_set_text_fmt(s_token_bar_max, "近7日最高 %s Token", recent_peak);
        s_token_sequence = data->sequence;
        s_token_drawn = true;
    }
    lv_obj_invalidate(s_token_bars);
}

static void build_token_page(void)
{
    static const char *const sources[] = {"全部工具", "Codex", "Claude Code", "Cursor", "OpenCode", "Gemini CLI"};
    dashboard_layout("Token 用量");
    add_profile_text(sources[s_token_source + 1], 18, 0x73C6B6, LV_TEXT_ALIGN_CENTER, 10, 48, 220, 23);
    s_token_sum = dashboard_label(13, 78, 214, 28, 20, 0xFFFFFF);
    s_token_stats = dashboard_label(13, 108, 214, 21, 12, 0xB9C5C8);
    add_profile_text("近7天用量", 12, 0x849297, LV_TEXT_ALIGN_LEFT, 13, 132, 214, 18);
    s_token_bars = dashboard_bars(150);
    s_token_bar_max = dashboard_label(13, 229, 214, 18, 12, 0xD7E0E2);
    s_token_connect = dashboard_label(13, 246, 216, 16, 11, 0x73C6B6);
    add_profile_text("上下选工具 · 确认键刷新配对码", 12, 0x849297, LV_TEXT_ALIGN_CENTER, 6, 261, 228, 16);
    open_pairing_if_needed();
    s_token_drawn = false;
    update_token();
}

static void update_wallet_page(void)
{
    badge_wallet_snapshot_t wallet;
    badge_wallet_snapshot(&wallet);

    char balance[48] = "等待同步";
    char converted[48] = "倍率折算  --";
    char provider[48] = "服务商  等待电脑同步";
    char models[96] = "等待电脑伴侣同步模型列表";
    if (wallet.has_data) {
        (void)snprintf(balance, sizeof(balance), "%s %lld.%02lld",
                       wallet.currency[0] ? wallet.currency : "USD",
                       (long long)(wallet.balance_minor / 100),
                       (long long)(wallet.balance_minor % 100));
        (void)snprintf(converted, sizeof(converted), "倍率折算  %lld.%02lld",
                       (long long)(wallet.converted_minor / 100),
                       (long long)(wallet.converted_minor % 100));
        (void)snprintf(provider, sizeof(provider), "服务商  %s",
                       wallet.provider[0] ? wallet.provider : "未知");
        models[0] = '\0';
        size_t used = 0;
        for (unsigned i = 0; i < wallet.model_count; ++i) {
            if (!wallet.models[i][0]) continue;
            int n = snprintf(models + used, sizeof(models) - used, "%s%s",
                             used ? "\n" : "", wallet.models[i]);
            if (n <= 0 || (size_t)n >= sizeof(models) - used) break;
            used += (size_t)n;
        }
        if (!used) strlcpy(models, "未发现可用模型", sizeof(models));
    }
    if (s_wallet_status && strcmp(lv_label_get_text(s_wallet_status), wallet.message) != 0)
        lv_label_set_text(s_wallet_status, wallet.message);
    if (s_wallet_balance && strcmp(lv_label_get_text(s_wallet_balance), balance) != 0)
        lv_label_set_text(s_wallet_balance, balance);
    if (s_wallet_detail && strcmp(lv_label_get_text(s_wallet_detail), converted) != 0)
        lv_label_set_text(s_wallet_detail, converted);
    if (s_wallet_provider && strcmp(lv_label_get_text(s_wallet_provider), provider) != 0)
        lv_label_set_text(s_wallet_provider, provider);
    if (s_wallet_models && strcmp(lv_label_get_text(s_wallet_models), models) != 0)
        lv_label_set_text(s_wallet_models, models);
}

static void build_wallet_page(void)
{
    dashboard_layout("Key 钱包");
    s_wallet_status = dashboard_label(12, 45, 216, 18, 12, 0x73C6B6);
    add_profile_text("API 余额", 12, 0x849297, LV_TEXT_ALIGN_LEFT, 12, 73, 216, 16);
    s_wallet_balance = dashboard_label(12, 91, 216, 37, 24, 0xF0C674);
    s_wallet_detail = dashboard_label(12, 134, 216, 24, 14, 0xD7E0E2);
    s_wallet_provider = dashboard_label(12, 166, 216, 16, 11, 0x849297);
    add_profile_text("可用模型", 11, 0x849297, LV_TEXT_ALIGN_LEFT, 12, 187, 216, 15);
    s_wallet_models = dashboard_label(12, 204, 216, 52, 11, 0xB9C5C8);
    add_profile_text("短按确认刷新 · 长按返回", 12, 0x849297,
                     LV_TEXT_ALIGN_CENTER, 8, 260, 224, 18);
    update_wallet_page();
}

static const char *const VIBE_TITLES[VIBE_ITEM_COUNT] = {
    "蓝牙开关", "Token 监控", "电脑性能", "Key 钱包",
};

static void build_vibe_root_page(void)
{
    dashboard_layout("Vibe 仪表盘");
    add_profile_text("电脑端数据中心", 12, 0x849297, LV_TEXT_ALIGN_CENTER,
                     12, 42, 216, 18);
    for (unsigned i = 0; i < VIBE_ITEM_COUNT; ++i) {
        const int y = 70 + (int)i * 38;
        const bool selected = i == s_vibe_item;
        icon_block(s_content, 18, y + 5, selected ? 9 : 6, 18,
                   selected ? 0x73C6B6 : 0x3A4548, false);
        add_profile_text(VIBE_TITLES[i], 16,
                         selected ? 0x73C6B6 : 0xFFFFFF,
                         LV_TEXT_ALIGN_LEFT, 38, y, 170, 26);
        if (selected) {
            const char *state = "确认进入";
            if (i == 0) {
                if (!s_ble_enabled) state = "已关闭";
                else if (!s_ble_started) state = "未启动";
                else if (!token_ble_ready()) state = "启动中";
                else if (token_ble_link() == 2) state = "已连接";
                else state = "已开启";
            }
            add_profile_text(state, 10, 0x849297, LV_TEXT_ALIGN_RIGHT,
                             164, y + 4, 58, 18);
        }
    }
    add_profile_text("上下选择 · 短按进入 · 长按返回", 12, 0x849297,
                     LV_TEXT_ALIGN_CENTER, 8, 260, 224, 18);
}

static void build_bluetooth_page(void)
{
    dashboard_layout("蓝牙开关");
    open_pairing_if_needed();
    s_ble_page_icon = create_status_icon(STATUS_ICON_BLUETOOTH, 108, 52);
    s_ble_headline = dashboard_label(12, 91, 216, 28, 20, 0x73C6B6);
    lv_obj_set_style_text_align(s_ble_headline, LV_TEXT_ALIGN_CENTER, 0);
    s_token_connect = dashboard_label(12, 130, 216, 32, 12, 0xD7E0E2);
    update_pair_status();
    add_profile_text("短按切换 · 长按返回", 12, 0x849297,
                     LV_TEXT_ALIGN_CENTER, 8, 260, 224, 18);
}

static void build_vibe_page(void)
{
    if (!s_vibe_subpage) {
        build_vibe_root_page();
        return;
    }
    switch (s_vibe_item) {
    case 0: build_bluetooth_page(); break;
    case 1: build_token_page(); break;
    case 2: build_pc_page(); break;
    default: build_wallet_page(); break;
    }
}

static void update_dashboards(lv_timer_t *timer)
{
    (void)timer;
    if (s_screen_dimmed) return;
    if (s_pc_readout) update_pc();
    if (s_token_sum) update_token();
    else if (s_token_connect) update_pair_status();
    if (s_wallet_status) update_wallet_page();
}

static void build_page(void)
{
    s_clock_label = s_battery_label = s_battery_icon = s_wifi_icon = s_bluetooth_icon = NULL;
    s_pc_readout = s_pc_chart = s_token_connect = s_token_sum = s_ble_headline = NULL;
    s_ble_page_icon = NULL;
    s_pc_cpu = s_pc_ram = s_pc_gpu = s_pc_vram = NULL;
    s_token_bars = s_token_bar_max = NULL;
    s_wallet_status = s_wallet_balance = s_wallet_detail = NULL;
    s_wallet_provider = s_wallet_models = NULL;
    lv_obj_clean(s_content);
    switch (s_nav.mode) {
    case BADGE_NAV_SETUP: build_setup_page(); break;
    case BADGE_NAV_HOME: build_profile_page(); break;
    case BADGE_NAV_MENU: build_menu_page(); break;
    case BADGE_NAV_CARD: build_qr_page(); break;
    case BADGE_NAV_FEATURE:
        switch (s_nav.feature) {
        case BADGE_FEATURE_VIBE: build_vibe_page(); break;
        case BADGE_FEATURE_WEATHER: build_weather_page(); break;
        case BADGE_FEATURE_SETTINGS:
            if (s_settings_network) build_network_page();
            else build_settings_page();
            break;
        }
        break;
    }
}

static void log_runtime_health(void)
{
    size_t free_bytes = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    UBaseType_t stack_words = uxTaskGetStackHighWaterMark(NULL);
    ESP_LOGI(TAG, "UI health: free=%u largest=%u input_stack_margin=%u words",
             (unsigned)free_bytes, (unsigned)largest, (unsigned)stack_words);
    if (largest < 12 * 1024 || stack_words < 512)
        ESP_LOGW(TAG, "Low UI memory/stack margin after page rebuild");
}

static void input_task(void *arg)
{
    (void)arg;
    input_event_t input;
    for (;;) {
        if (xQueueReceive(s_input_queue, &input, portMAX_DELAY) != pdTRUE) continue;
        if (input.event == INPUT_REFRESH) {
            if (!s_ui_ready) continue;
            if (s_nav.mode == BADGE_NAV_SETUP && badge_portal_setup_complete()) {
                badge_portal_mark_setup_completed();
                (void)badge_nav_dispatch(&s_nav, BADGE_NAV_SETUP_READY);
                start_weather_worker();
                schedule_ble_start();
            }
            if (bsp_lvgl_lock(500)) { build_page(); bsp_lvgl_unlock(); }
            continue;
        }
        s_last_input_us = esp_timer_get_time();
        if (s_screen_dimmed) {
            bsp_display_backlight(s_brightness);
            s_screen_dimmed = false;
            // 熄屏期间跳过了状态刷新，亮屏后补一次，其余时间继续按变化才画。
            update_clock(NULL);
            update_indicators(NULL);
        }
        badge_nav_event_t event;
        if (input.event == BSP_BTN_LONG && input.button == BSP_BTN_OK)
            event = BADGE_NAV_CONFIRM_LONG;
        else if (input.event == BSP_BTN_CLICK && input.button == BSP_BTN_OK)
            event = BADGE_NAV_CONFIRM;
        else if (input.event == BSP_BTN_LONG && input.button == BSP_BTN_UP)
            event = BADGE_NAV_UP_LONG;
        else if (input.event == BSP_BTN_CLICK && input.button == BSP_BTN_UP)
            event = BADGE_NAV_UP;
        else if (input.event == BSP_BTN_LONG && input.button == BSP_BTN_DOWN)
            event = BADGE_NAV_DOWN_LONG;
        else if (input.event == BSP_BTN_CLICK && input.button == BSP_BTN_DOWN)
            event = BADGE_NAV_DOWN;
        else continue;

        bool changed = false;
        if (s_nav.mode == BADGE_NAV_FEATURE && s_nav.feature == BADGE_FEATURE_SETTINGS) {
            if (s_settings_network) {
                if (event == BADGE_NAV_CONFIRM_LONG) { s_settings_network = false; changed = true; }
            } else if (event == BADGE_NAV_UP) {
                s_selected_setting = (s_selected_setting + SETTING_COUNT - 1) % SETTING_COUNT;
                changed = true;
            } else if (event == BADGE_NAV_DOWN) {
                s_selected_setting = (s_selected_setting + 1) % SETTING_COUNT;
                changed = true;
            } else if (event == BADGE_NAV_CONFIRM) {
                switch (s_selected_setting) {
                case 0: s_volume = (uint8_t)((s_volume + 10) % 110); break;
                case 1: s_brightness = s_brightness >= 100 ? 20 : (uint8_t)(s_brightness + 20); break;
                case 2: s_auto_off = (uint8_t)((s_auto_off + 1) % 7); break;
                case 3:
                    s_wifi_enabled = !s_wifi_enabled;
                    (void)badge_portal_set_wifi_enabled(s_wifi_enabled);
                    break;
                case 4:
                    s_ble_enabled = !s_ble_enabled;
                    if (s_ble_enabled && !s_ble_start_pending) (void)start_ble_service(true);
                    else if (s_ble_started) token_ble_enable(false);
                    break;
                case 5: s_settings_network = true; break;
                }
                settings_save();
                bsp_display_backlight(s_brightness);
                changed = true;
            } else {
                changed = badge_nav_dispatch(&s_nav, event);
            }
        } else if (s_nav.mode == BADGE_NAV_FEATURE && s_nav.feature == BADGE_FEATURE_VIBE) {
            if (!s_vibe_subpage) {
                if (event == BADGE_NAV_UP) {
                    s_vibe_item = (s_vibe_item + VIBE_ITEM_COUNT - 1) % VIBE_ITEM_COUNT;
                    changed = true;
                } else if (event == BADGE_NAV_DOWN) {
                    s_vibe_item = (s_vibe_item + 1) % VIBE_ITEM_COUNT;
                    changed = true;
                } else if (event == BADGE_NAV_CONFIRM) {
                    s_vibe_subpage = true;
                    if (s_vibe_item == 0 && s_ble_enabled && !s_ble_started && !s_ble_start_pending)
                        (void)start_ble_service(true);
                    changed = true;
                } else {
                    changed = badge_nav_dispatch(&s_nav, event);
                    if (changed && s_nav.mode != BADGE_NAV_FEATURE) s_vibe_subpage = false;
                }
            } else if (event == BADGE_NAV_CONFIRM_LONG) {
                s_vibe_subpage = false;
                changed = true;
            } else if (event == BADGE_NAV_CONFIRM && s_vibe_item == 0) {
                const badge_ble_action_t action = badge_ble_confirm_action(s_ble_enabled, s_ble_started);
                if (action == BADGE_BLE_RETRY) {
                    if (!s_ble_start_pending) (void)start_ble_service(true);
                } else {
                    s_ble_enabled = action == BADGE_BLE_ENABLE;
                    if (s_ble_enabled && !s_ble_start_pending) (void)start_ble_service(true);
                    else if (!s_ble_enabled && s_ble_started) token_ble_enable(false);
                }
                settings_save();
                changed = true;
            } else if (event == BADGE_NAV_CONFIRM &&
                       (s_vibe_item == 1 || s_vibe_item == 2) &&
                       s_ble_enabled && token_ble_link() != 2) {
                if (s_ble_started || (!s_ble_start_pending && start_ble_service(true))) token_ble_pair_window();
                changed = true;
            }
        } else if (s_nav.mode == BADGE_NAV_FEATURE && event != BADGE_NAV_CONFIRM_LONG) {
            changed = badge_nav_dispatch(&s_nav, event);
        } else {
            changed = badge_nav_dispatch(&s_nav, event);
        }
        if (!changed) continue;
        if (bsp_lvgl_lock(500)) { build_page(); bsp_lvgl_unlock(); log_runtime_health(); }
    }
}

static void on_portal_changed(void)
{
    const input_event_t input = { .button = BSP_BTN_OK, .event = INPUT_REFRESH };
    if (s_input_queue) (void)xQueueSend(s_input_queue, &input, 0);
}

static void on_button(bsp_btn_t button, bsp_btn_ev_t event, void *user)
{
    (void)user;
    if (event != BSP_BTN_CLICK && event != BSP_BTN_LONG) return;
    const input_event_t input = { button, event };
    (void)xQueueSend(s_input_queue, &input, 0);
}

static void token_worker(void *arg)
{
    (void)arg;
    for (;;) {
        token_ble_poll();
        vTaskDelay(pdMS_TO_TICKS(180));
    }
}

static bool start_ble_service(bool advertise)
{
    if (!s_ble_enabled) return false;
    if (s_ble_started) {
        token_ble_enable(advertise);
        return true;
    }

    const size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    if (largest < 48 * 1024) {
        ESP_LOGW(TAG, "BLE deferred: largest internal block %u B < 48 KB",
                 (unsigned)largest);
        return false;
    }
    token_ble_enable(false);
    esp_err_t err = token_ble_start();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "BLE initialization failed after portal startup: %s",
                 esp_err_to_name(err));
        return false;
    }
    s_ble_started = true;
    token_ble_enable(advertise && s_ble_enabled);
    log_startup_health("bluetooth-ready");
    if (!s_token_worker_started) {
        if (xTaskCreate(token_worker, "badge_token", 3584, NULL, 2, NULL) == pdPASS)
            s_token_worker_started = true;
        else
            ESP_LOGW(TAG, "Token worker could not start");
    }
    return true;
}

static void ble_start_worker(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(1800));
    (void)start_ble_service(true);
    s_ble_start_pending = false;
    vTaskDelete(NULL);
}

static void schedule_ble_start(void)
{
    if (!s_ble_enabled || s_ble_started || s_ble_start_pending) return;
    s_ble_start_pending = true;
    if (xTaskCreate(ble_start_worker, "badge_ble_start", 4096, NULL, 2, NULL) != pdPASS) {
        s_ble_start_pending = false;
        ESP_LOGW(TAG, "BLE startup worker could not start");
    }
}

static void start_weather_worker(void)
{
    if (s_weather_worker_started) return;
    if (xTaskCreate(weather_task, "badge_weather", 10240, NULL, 3, NULL) == pdPASS)
        s_weather_worker_started = true;
    else
        ESP_LOGW(TAG, "Weather worker could not start");
}

static void log_startup_health(const char *stage)
{
    ESP_LOGI(TAG, "Boot checkpoint %s: free=%u largest=%u stack_margin=%u bytes",
             stage, (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
}

static bool show_startup_screen(void)
{
    if (!bsp_lvgl_lock(1000)) {
        ESP_LOGE(TAG, "Startup screen could not acquire the LVGL lock");
        return false;
    }
    s_screen = lv_obj_create(NULL);
    if (!s_screen) {
        bsp_lvgl_unlock();
        ESP_LOGE(TAG, "Startup screen allocation failed");
        return false;
    }
    lv_obj_set_style_bg_color(s_screen, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_screen, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_screen, 0, 0);
    lv_obj_set_style_pad_all(s_screen, 10, 0);
    lv_obj_set_flex_flow(s_screen, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_screen, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    s_page_label = make_label(s_screen, "", 16, 0x70D9C2, LV_TEXT_ALIGN_CENTER);
    lv_obj_set_height(s_page_label, 26);
    s_content = lv_obj_create(s_screen);
    lv_obj_set_size(s_content, 220, 244);
    lv_obj_set_style_bg_opa(s_content, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_content, 0, 0);
    lv_obj_set_style_pad_all(s_content, 0, 0);
    lv_obj_set_flex_flow(s_content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_content, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    s_footer = make_label(s_screen, "", 16, 0x909090, LV_TEXT_ALIGN_CENTER);
    lv_obj_set_height(s_footer, 22);
    (void)make_label(s_content, "工牌启动中…", 18, 0x73C6B6, LV_TEXT_ALIGN_CENTER);
    lv_screen_load(s_screen);
    lv_refr_now(NULL);
    bsp_lvgl_unlock();
    vTaskDelay(pdMS_TO_TICKS(100));
    log_startup_health("screen-ready");
    return true;
}

void app_main(void)
{
    (void)setenv("TZ", "CST-8", 1);
    tzset();
    ESP_LOGI(TAG, "Personal Passport badge starting");
    init_fonts();
    (void)bsp_i2c_init();
    if (bsp_display_init() != ESP_OK || !bsp_lvgl_init()) {
        ESP_LOGE(TAG, "Display initialization failed");
        return;
    }
    bsp_display_backlight(100);
    if (!show_startup_screen()) return;
    s_avatar_image = badge_avatar;
    s_input_queue = xQueueCreate(INPUT_QUEUE_DEPTH, sizeof(input_event_t));
    if (!s_input_queue || xTaskCreate(input_task, "badge_input", 6144,
                                      NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Button/input initialization failed");
        return;
    }
    if (badge_portal_nvs_init() != ESP_OK) {
        ESP_LOGE(TAG, "NVS init failed; using portal-safe defaults");
    } else {
        settings_load();
    }

    /* On a previously configured badge, reserve BLE's contiguous memory
     * before Wi-Fi fragments the heap. First setup still prioritizes AP. */
    const bool previously_configured = badge_portal_setup_persisted();
    if (previously_configured && s_ble_enabled) (void)start_ble_service(false);
    esp_err_t portal_err = badge_portal_start(on_portal_changed);
    log_startup_health("portal-ready");
    badge_portal_set_weather_status("等待天气", false);
    s_portal_ready = portal_err == ESP_OK;
    s_portal_err = portal_err;
    if (!s_portal_ready) ESP_LOGE(TAG, "Configuration hotspot failed: %s", esp_err_to_name(portal_err));
    token_ble_load_cache();
    log_startup_health("ble-data-ready");
    const bool configured = badge_portal_setup_was_completed();
    if (!configured) s_wifi_enabled = true;
    if (configured && s_ble_enabled) (void)start_ble_service(true);
    (void)badge_portal_set_wifi_enabled(s_wifi_enabled);
    badge_nav_init(&s_nav, configured);
    s_last_input_us = esp_timer_get_time();
    bsp_display_backlight(s_brightness);
    if (badge_portal_has_avatar()) {
        s_avatar_image.header.cf = LV_COLOR_FORMAT_NATIVE;
        s_avatar_image.header.w = BADGE_AVATAR_WIDTH;
        s_avatar_image.header.h = BADGE_AVATAR_HEIGHT;
        s_avatar_image.header.stride = BADGE_AVATAR_WIDTH * 2;
        s_avatar_image.data_size = BADGE_AVATAR_BYTES;
        s_avatar_image.data = badge_portal_avatar();
    }
    if (!bsp_lvgl_lock(1000)) return;
    build_page();
    log_startup_health("first-page-built");
    s_ui_ready = true;
    if (s_nav.mode == BADGE_NAV_SETUP && badge_portal_setup_complete()) {
        badge_portal_mark_setup_completed();
        (void)badge_nav_dispatch(&s_nav, BADGE_NAV_SETUP_READY);
        build_page();
    }
    (void)lv_timer_create(update_clock, 1000, NULL);
    (void)lv_timer_create(update_indicators, 1000, NULL);
    (void)lv_timer_create(update_dashboards, 1000, NULL);
    bsp_lvgl_unlock();
    if (bsp_button_init(on_button, NULL) != ESP_OK) {
        ESP_LOGE(TAG, "Button initialization failed");
    }
    if (configured) start_weather_worker();
    if (xTaskCreate(battery_task, "badge_battery", 4096, NULL, 3, NULL) != pdPASS) {
        ESP_LOGW(TAG, "Battery gauge worker could not start");
    }
    if (bsp_lvgl_lock(500)) {
        update_indicators(NULL);
        bsp_lvgl_unlock();
    }
}
