#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#define BADGE_QR_FILENAME "usercard.bin"
#define BADGE_QR_LVGL_PATH "S:/" BADGE_QR_FILENAME

enum {
    BADGE_AVATAR_WIDTH = 90,
    BADGE_AVATAR_HEIGHT = 120,
    BADGE_AVATAR_BYTES = BADGE_AVATAR_WIDTH * BADGE_AVATAR_HEIGHT * 2,
    BADGE_QR_WIDTH = 240,
    BADGE_QR_HEIGHT = 320,
    BADGE_QR_BYTES = BADGE_QR_WIDTH * BADGE_QR_HEIGHT * 2,
};

typedef struct {
    char name[64];
    char english[96];
    char id[72];
    char institute[128];
    char degree[100];
    char phone[32];
    char email[80];
    char valid_until[48];
} badge_profile_t;

typedef void (*badge_portal_changed_cb_t)(void);

/* 只做 NVS 初始化（含坏页/版本变更恢复）。BLE 需要在 portal 之前启动，
 * 先调它让 NimBLE 的 bond 存储可用；portal 内部会再调一次（幂等）。 */
esp_err_t badge_portal_nvs_init(void);
/* Read the completed-setup markers from NVS before starting Wi-Fi. */
bool badge_portal_setup_persisted(void);

esp_err_t badge_portal_start(badge_portal_changed_cb_t changed_cb);
bool badge_portal_setup_complete(void);
bool badge_portal_setup_was_completed(void);
void badge_portal_mark_setup_completed(void);
void badge_portal_get_profile(badge_profile_t *profile);
const uint8_t *badge_portal_avatar(void);
bool badge_portal_has_avatar(void);
bool badge_portal_has_qr(void);
bool badge_portal_get_weather_place(char *location, size_t capacity, bool *connected);
esp_err_t badge_portal_set_wifi_enabled(bool enabled);
void badge_portal_set_weather_status(const char *text, bool ready);


#define BADGE_LOGO_WIDTH 240
#define BADGE_LOGO_HEIGHT 66
#define BADGE_LOGO_LVGL_PATH "S:/logo.bin"
bool badge_portal_has_logo(void);
