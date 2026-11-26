#include "badge_portal.h"
#include <stdatomic.h>

#include <stdio.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>

#include "bsp_display.h"
#include "badge_network_policy.h"
#include "cJSON.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_spiffs.h"
#include "esp_wifi.h"
#include "lvgl.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

extern const uint8_t _binary_badge_portal_html_start[];
extern const uint8_t _binary_badge_portal_html_end[];

static const char *TAG = "badge_portal";
static const char *const PROFILE_KEY = "profile_v2";
static const char *const PROFILE_RESET_KEY = "content_v";
static char s_wifi_ssid[33];
static char s_wifi_password[65];
static char s_weather_place[48];
static char s_weather_status[64] = "等待天气";
static bool s_weather_status_ready;
static bool s_station_connected;
static bool s_wifi_enabled = true;
static const char *const AVATAR_PATH = "/spiffs/avatar.rgb";
static const char *const AVATAR_TEMP_PATH = "/spiffs/avatar.tmp";
static const char *const QR_PATH = "/spiffs/" BADGE_QR_FILENAME;
static const char *const LEGACY_QR_PATH = "/spiffs/userqr.rgb";
static const char *const QR_BACKUP_PATH = "/spiffs/usercard.bak";
static const char *const QR_TEMP_PATH = "/spiffs/userqr.tmp";
static const char *const DEFAULT_PROFILE =
    "{\"name\":\"示例姓名\",\"english\":\"Sample Name\"," 
    "\"id\":\"ID-000001\",\"institute\":\"城市研究中心\"," 
    "\"degree\":\"城市研究员\",\"phone\":\"+86-000-0000-0000\","
    "\"email\":\"name@example.org\",\"valid_until\":\"长期有效\"}";





static badge_profile_t s_profile;
static uint8_t s_avatar[BADGE_AVATAR_BYTES];
static bool s_has_avatar;
static bool s_has_qr;
static atomic_bool s_has_logo;
#define LOGO_PATH "/spiffs/logo.bin"
#define LOGO_TEMP "/spiffs/logo.tmp"
#define LOGO_BACKUP "/spiffs/logo.bak"
#define LOGO_BYTES (BADGE_LOGO_WIDTH * BADGE_LOGO_HEIGHT * 2)
static const lv_image_header_t LOGO_HEADER = {
    .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
    .w = BADGE_LOGO_WIDTH, .h = BADGE_LOGO_HEIGHT, .stride = BADGE_LOGO_WIDTH * 2,
};
bool badge_portal_has_logo(void) { return atomic_load(&s_has_logo); }
static bool logo_ready(void)
{
    FILE *file = fopen(LOGO_PATH, "rb");
    if (!file) return false;
    bool ready = fseek(file, 0, SEEK_END) == 0 && ftell(file) == sizeof(LOGO_HEADER) + LOGO_BYTES;
    fclose(file);
    return ready;
}
static bool s_spiffs_ready;
static bool s_profile_saved;
static bool s_network_saved;
static bool s_setup_completed;
static SemaphoreHandle_t s_profile_mutex;
static badge_portal_changed_cb_t s_changed_cb;
static httpd_handle_t s_server;
static esp_netif_t *s_ap_netif;
static esp_netif_t *s_sta_netif;

static void configure_sta_dns_fallback(void)
{
    if (!s_sta_netif) return;
    esp_netif_dns_info_t dns = { .ip = ESP_IP4ADDR_INIT(223, 5, 5, 5) };
    esp_err_t err = esp_netif_set_dns_info(s_sta_netif, ESP_NETIF_DNS_FALLBACK, &dns);
    if (err != ESP_OK)
        ESP_LOGW(TAG, "Could not set DNS fallback: %s", esp_err_to_name(err));
}

static bool spiffs_was_initialized(void)
{
    nvs_handle_t nvs;
    if (nvs_open("badge", NVS_READONLY, &nvs) != ESP_OK) return false;
    uint8_t initialized = 0;
    esp_err_t err = nvs_get_u8(nvs, "fs_ready", &initialized);
    nvs_close(nvs);
    return err == ESP_OK && initialized == 1;
}

static void mark_spiffs_initialized(void)
{
    nvs_handle_t nvs;
    if (nvs_open("badge", NVS_READWRITE, &nvs) != ESP_OK) return;
    esp_err_t err = nvs_set_u8(nvs, "fs_ready", 1);
    if (err == ESP_OK) err = nvs_commit(nvs);
    if (err != ESP_OK) ESP_LOGW(TAG, "Could not record avatar filesystem initialization");
    nvs_close(nvs);
}

static bool clear_old_personal_data(void)
{
    nvs_handle_t nvs;
    if (nvs_open("badge", NVS_READWRITE, &nvs) != ESP_OK) return false;
    uint8_t version = 0;
    esp_err_t err = nvs_get_u8(nvs, PROFILE_RESET_KEY, &version);
    if (err == ESP_OK && version == 2) {
        nvs_close(nvs);
        return true;
    }
    const char *old_keys[] = { "profile", "profile_v2" };
    for (size_t i = 0; i < sizeof(old_keys) / sizeof(old_keys[0]); ++i) {
        err = nvs_erase_key(nvs, old_keys[i]);
        if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
            nvs_close(nvs);
            return false;
        }
    }
    if (nvs_commit(nvs) != ESP_OK) {
        nvs_close(nvs);
        return false;
    }
    const char *old_files[] = {
        AVATAR_PATH, AVATAR_TEMP_PATH, QR_PATH, QR_TEMP_PATH, QR_BACKUP_PATH, LEGACY_QR_PATH
    };
    for (size_t i = 0; i < sizeof(old_files) / sizeof(old_files[0]); ++i) {
        if (remove(old_files[i]) != 0 && errno != ENOENT) {
            ESP_LOGE(TAG, "Could not clear old personal image (%d)", errno);
            nvs_close(nvs);
            return false;
        }
    }
    err = nvs_set_u8(nvs, PROFILE_RESET_KEY, 2);
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    if (err != ESP_OK) ESP_LOGE(TAG, "Could not mark personal-data reset: %s", esp_err_to_name(err));
    return err == ESP_OK;
}

static bool copy_field(char *dst, size_t capacity, const cJSON *object,
                       const char *key)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsString(item) || !item->valuestring) return false;
    size_t len = strlen(item->valuestring);
    if (len >= capacity) return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char ch = (unsigned char)item->valuestring[i];
        if (ch < 0x20 && ch != '\n') return false;
    }
    memcpy(dst, item->valuestring, len + 1);
    return true;
}

static bool copy_optional_field(char *dst, size_t capacity, const cJSON *object,
                                const char *key, const char *fallback)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!item) {
        size_t len = strlen(fallback);
        if (len >= capacity) return false;
        memcpy(dst, fallback, len + 1);
        return true;
    }
    return copy_field(dst, capacity, object, key);
}

static bool profile_from_json(badge_profile_t *profile, const cJSON *root)
{
    memset(profile, 0, sizeof(*profile));
    return copy_field(profile->name, sizeof(profile->name), root, "name") &&
           copy_field(profile->english, sizeof(profile->english), root, "english") &&
           copy_field(profile->id, sizeof(profile->id), root, "id") &&
           copy_optional_field(profile->phone, sizeof(profile->phone), root, "phone",
                               "+86-000-0000-0000") &&
           copy_optional_field(profile->email, sizeof(profile->email), root, "email",
                               "name@example.org") &&
           copy_field(profile->institute, sizeof(profile->institute), root, "institute") &&
           copy_field(profile->degree, sizeof(profile->degree), root, "degree") &&
           copy_optional_field(profile->valid_until, sizeof(profile->valid_until),
                               root, "valid_until", "长期有效");
}

static bool profile_load(void)
{
    nvs_handle_t nvs;
    if (nvs_open("badge", NVS_READONLY, &nvs) != ESP_OK) return false;
    size_t size = 0;
    esp_err_t err = nvs_get_str(nvs, PROFILE_KEY, NULL, &size);
    if (err != ESP_OK || size > 1400) {
        nvs_close(nvs);
        return false;
    }
    char *json = malloc(size);
    if (!json) { nvs_close(nvs); return false; }
    err = nvs_get_str(nvs, PROFILE_KEY, json, &size);
    nvs_close(nvs);
    cJSON *root = err == ESP_OK ? cJSON_Parse(json) : NULL;
    free(json);
    bool ok = root && profile_from_json(&s_profile, root);
    cJSON_Delete(root);
    return ok;
}

/* Only the firmware writes LVGL file headers. The portal accepts fixed-size RGB565 data. */
static const lv_image_header_t QR_HEADER = {
    .magic = LV_IMAGE_HEADER_MAGIC,
    .cf = LV_COLOR_FORMAT_RGB565,
    .w = BADGE_QR_WIDTH,
    .h = BADGE_QR_HEIGHT,
    .stride = BADGE_QR_WIDTH * 2,
};

static bool qr_file_ready(void)
{
    struct stat info;
    return stat(QR_PATH, &info) == 0 && info.st_size == (off_t)(sizeof(QR_HEADER) + BADGE_QR_BYTES);
}

static bool migrate_legacy_qr(void)
{
    enum { LEGACY_EDGE = 144, X_PAD = (BADGE_QR_WIDTH - LEGACY_EDGE) / 2,
           Y_PAD = (BADGE_QR_HEIGHT - LEGACY_EDGE) / 2 };
    struct stat info;
    if (stat(LEGACY_QR_PATH, &info) != 0 || info.st_size != LEGACY_EDGE * LEGACY_EDGE * 2)
        return false;
    FILE *legacy = fopen(LEGACY_QR_PATH, "rb");
    if (!legacy) return false;
    FILE *output = fopen(QR_TEMP_PATH, "wb");
    if (!output) { fclose(legacy); return false; }
    uint8_t row[BADGE_QR_WIDTH * 2];
    bool ok = fwrite(&QR_HEADER, 1, sizeof(QR_HEADER), output) == sizeof(QR_HEADER);
    for (int y = 0; ok && y < BADGE_QR_HEIGHT; ++y) {
        memset(row, 0xFF, sizeof(row));
        if (y >= Y_PAD && y < Y_PAD + LEGACY_EDGE)
            ok = fread(row + X_PAD * 2, 1, LEGACY_EDGE * 2, legacy) == LEGACY_EDGE * 2;
        if (ok) ok = fwrite(row, 1, sizeof(row), output) == sizeof(row);
    }
    fclose(legacy);
    if (fclose(output) != 0) ok = false;
    if (ok && rename(QR_TEMP_PATH, QR_PATH) == 0) return true;
    remove(QR_TEMP_PATH);
    return false;
}

static esp_err_t spiffs_start(void)
{
    esp_vfs_spiffs_conf_t conf = {
        .base_path = "/spiffs",
        .partition_label = "spiffs",
        .max_files = 4,
        .format_if_mount_failed = false,
    };
    esp_err_t err = esp_vfs_spiffs_register(&conf);
    if (err == ESP_FAIL && !spiffs_was_initialized()) {
        if (esp_spiffs_format("spiffs") == ESP_OK)
            err = esp_vfs_spiffs_register(&conf);
    }
    if (err != ESP_OK) return err;
    s_spiffs_ready = true;
    mark_spiffs_initialized();
    bool reset_ok = clear_old_personal_data();
    if (!reset_ok) ESP_LOGE(TAG, "Personal-data reset incomplete; using blank profile and images");
    if (reset_ok) (void)profile_load();
    if (!reset_ok) return ESP_OK;
    FILE *file = fopen(AVATAR_PATH, "rb");
    if (file) {
        size_t count = fread(s_avatar, 1, sizeof(s_avatar), file);
        bool valid = count == sizeof(s_avatar) && fgetc(file) == EOF;
        if (fclose(file) != 0) valid = false;
        if (valid) s_has_avatar = true;
    }
    if (qr_file_ready()) {
        remove(QR_BACKUP_PATH);
    } else {
        (void)rename(QR_BACKUP_PATH, QR_PATH);
    }
    s_has_qr = qr_file_ready() || migrate_legacy_qr();
    if (!logo_ready()) {
        remove(LOGO_PATH);
        (void)rename(LOGO_BACKUP, LOGO_PATH);
    } else remove(LOGO_BACKUP);
    remove(LOGO_TEMP);
    atomic_store(&s_has_logo, logo_ready());
    return ESP_OK;
}

static esp_err_t root_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    const size_t html_size = (size_t)(_binary_badge_portal_html_end -
                                      _binary_badge_portal_html_start);
    return httpd_resp_send(req, (const char *)_binary_badge_portal_html_start,
                           (ssize_t)html_size);
}

static esp_err_t status_get(httpd_req_t *req)
{
    badge_profile_t profile;
    badge_portal_get_profile(&profile);
    cJSON *root = cJSON_CreateObject();
    if (!root) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "memory");
    cJSON_AddStringToObject(root, "name", profile.name);
    cJSON_AddStringToObject(root, "english", profile.english);
    cJSON_AddStringToObject(root, "id", profile.id);
    cJSON_AddStringToObject(root, "phone", profile.phone);
    cJSON_AddStringToObject(root, "email", profile.email);
    cJSON_AddStringToObject(root, "institute", profile.institute);
    cJSON_AddStringToObject(root, "degree", profile.degree);
    cJSON_AddStringToObject(root, "valid_until", profile.valid_until);
    cJSON_AddBoolToObject(root, "avatar", s_has_avatar);
    cJSON_AddBoolToObject(root, "qr", s_has_qr);
    cJSON_AddBoolToObject(root, "logo", badge_portal_has_logo());
    cJSON_AddBoolToObject(root, "wallet_companion_only", true);
    cJSON_AddStringToObject(root, "ssid", s_wifi_ssid);
    cJSON_AddBoolToObject(root, "password_saved", s_wifi_password[0] != '\0');
    cJSON_AddStringToObject(root, "place", s_weather_place);
    cJSON_AddBoolToObject(root, "wifi_connected", s_station_connected);
    char weather[64];
    bool weather_ready;
    if (s_profile_mutex) xSemaphoreTake(s_profile_mutex, portMAX_DELAY);
    strlcpy(weather, s_weather_status, sizeof(weather));
    weather_ready = s_weather_status_ready;
    if (s_profile_mutex) xSemaphoreGive(s_profile_mutex);
    cJSON_AddStringToObject(root, "weather", weather);
    cJSON_AddBoolToObject(root, "weather_ready", weather_ready);
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "memory");
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    esp_err_t err = httpd_resp_sendstr(req, json);
    cJSON_free(json);
    return err;
}

static esp_err_t avatar_get(httpd_req_t *req)
{
    if (!s_has_avatar) return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "no avatar");
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)s_avatar, sizeof(s_avatar));
}

static esp_err_t stream_image(httpd_req_t *req, const char *path, size_t header)
{
    FILE *file = fopen(path, "rb");
    if (!file || fseek(file, header, SEEK_SET) != 0) {
        if (file) fclose(file);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "image open failed");
    }
    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    char chunk[1024];
    size_t count;
    esp_err_t err = ESP_OK;
    while ((count = fread(chunk, 1, sizeof(chunk), file)) > 0) {
        err = httpd_resp_send_chunk(req, chunk, count);
        if (err != ESP_OK) break;
    }
    if (ferror(file)) err = ESP_FAIL;
    fclose(file);
    return err == ESP_OK ? httpd_resp_send_chunk(req, NULL, 0) : err;
}

static esp_err_t qr_get(httpd_req_t *req)
{
    if (!s_has_qr) return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "no qr image");
    return stream_image(req, QR_PATH, sizeof(QR_HEADER));
}

static esp_err_t logo_get(httpd_req_t *req)
{
    if (!badge_portal_has_logo()) return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "default logo");
    return stream_image(req, LOGO_PATH, sizeof(LOGO_HEADER));
}

/* Keep large uploads in flash and leave the current image intact until the upload completes. */
static const char *receive_image(httpd_req_t *req, const char *temp_path, const lv_image_header_t *header)
{
    FILE *file = fopen(temp_path, "wb");
    if (!file) return "storage open failed";

    const char *error = NULL;
    uint8_t chunk[1024];
    size_t received = 0;
    if (header && fwrite(header, 1, sizeof(*header), file) != sizeof(*header))
        error = "storage write failed";
    while (!error && received < req->content_len) {
        size_t wanted = req->content_len - received;
        if (wanted > sizeof(chunk)) wanted = sizeof(chunk);
        int n = httpd_req_recv(req, (char *)chunk, (int)wanted);
        if (n <= 0) error = "upload interrupted; retry";
        else if (fwrite(chunk, 1, (size_t)n, file) != (size_t)n) error = "storage write failed";
        else received += (size_t)n;
    }
    if (fclose(file) != 0 && !error) error = "storage close failed";
    if (error) {
        ESP_LOGW(TAG, "Image upload stopped after %u/%u bytes: %s",
                 (unsigned)received, (unsigned)req->content_len, error);
        remove(temp_path);
    }
    return error;
}

static esp_err_t image_post(httpd_req_t *req, bool is_qr)
{
    const size_t bytes = is_qr ? BADGE_QR_BYTES : BADGE_AVATAR_BYTES;
    const char *const path = is_qr ? QR_PATH : AVATAR_PATH;
    const char *const temp_path = is_qr ? QR_TEMP_PATH : AVATAR_TEMP_PATH;
    if (!s_spiffs_ready)
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "storage unavailable");
    if (req->content_len != bytes)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid image size");
    const char *error = receive_image(req, temp_path, is_qr ? &QR_HEADER : NULL);
    if (error) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, error);
    if (!bsp_lvgl_lock(1000)) {
        remove(temp_path);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "display busy; retry");
    }

    if (is_qr) {
        /* SPIFFS rename cannot overwrite an existing file. Retain it until the swap succeeds. */
        const int archived = rename(path, QR_BACKUP_PATH);
        if (archived != 0 && errno != ENOENT) error = "storage replace failed";
        else if (rename(temp_path, path) != 0) {
            if (archived == 0) (void)rename(QR_BACKUP_PATH, path);
            s_has_qr = qr_file_ready();
            error = "storage rename failed";
        } else {
            s_has_qr = true;
            remove(QR_BACKUP_PATH);
        }
    } else if (remove(path) != 0 && errno != ENOENT) {
        error = "storage replace failed";
    } else if (rename(temp_path, path) != 0) {
        error = "storage rename failed";
    } else {
        FILE *file = fopen(path, "rb");
        bool loaded = file && fread(s_avatar, 1, sizeof(s_avatar), file) == sizeof(s_avatar);
        if (file && fclose(file) != 0) loaded = false;
        if (loaded) s_has_avatar = true;
        else error = "image readback failed";
    }

    bsp_lvgl_unlock();
    if (error) {
        remove(temp_path);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, error);
    }
    if (s_changed_cb) s_changed_cb();
    return httpd_resp_sendstr(req, "ok");
}

static esp_err_t avatar_post(httpd_req_t *req)
{
    return image_post(req, false);
}

static esp_err_t qr_post(httpd_req_t *req)
{
    return image_post(req, true);
}

static esp_err_t logo_post(httpd_req_t *req)
{
    if (!s_spiffs_ready) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "storage unavailable");
    if (req->content_len != LOGO_BYTES && req->content_len != 0)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid logo size");
    const bool custom = req->content_len != 0;
    if (custom) {
        const char *error = receive_image(req, LOGO_TEMP, &LOGO_HEADER);
        if (error) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, error);
    }
    if (!bsp_lvgl_lock(1000)) {
        remove(LOGO_TEMP);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "display busy; retry");
    }
    bool ok;
    if (custom) {
        int archived = rename(LOGO_PATH, LOGO_BACKUP);
        ok = (archived == 0 || errno == ENOENT) && rename(LOGO_TEMP, LOGO_PATH) == 0;
        if (!ok && archived == 0) (void)rename(LOGO_BACKUP, LOGO_PATH);
        if (ok) remove(LOGO_BACKUP);
    } else {
        ok = remove(LOGO_BACKUP) == 0 || errno == ENOENT;
        if (ok) ok = remove(LOGO_PATH) == 0 || errno == ENOENT;
    }
    remove(LOGO_TEMP);
    atomic_store(&s_has_logo, logo_ready());
    lv_image_cache_drop(BADGE_LOGO_LVGL_PATH);
    bsp_lvgl_unlock();
    if (!ok) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "logo storage failed");
    if (s_changed_cb) s_changed_cb();
    return httpd_resp_sendstr(req, "OK");
}

static esp_err_t time_post(httpd_req_t *req)
{
    if (req->content_len == 0 || req->content_len >= 64)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid time size");
    char body[64] = {0};
    size_t received = 0;
    while (received < req->content_len) {
        int n = httpd_req_recv(req, body + received, (int)(req->content_len - received));
        if (n <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "upload interrupted");
        received += (size_t)n;
    }
    cJSON *root = cJSON_Parse(body);
    const cJSON *epoch = root ? cJSON_GetObjectItemCaseSensitive(root, "epoch") : NULL;
    if (!cJSON_IsNumber(epoch) || epoch->valuedouble < 1704067200.0 || epoch->valuedouble > 4102444800.0) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid epoch");
    }
    struct timeval now = { .tv_sec = (time_t)epoch->valuedouble, .tv_usec = 0 };
    cJSON_Delete(root);
    if (settimeofday(&now, NULL) != 0)
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "clock update failed");
    return httpd_resp_sendstr(req, "ok");
}

static esp_err_t config_post(httpd_req_t *req)
{
    ESP_LOGI(TAG, "profile save begin: bytes=%u free=%u largest=%u stack=%u",
             (unsigned)req->content_len, (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    if (req->content_len == 0 || req->content_len > 1400)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid profile size");
    char *body = calloc(1, req->content_len + 1);
    if (!body) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "memory");
    size_t received = 0;
    while (received < req->content_len) {
        int n = httpd_req_recv(req, body + received,
                               (int)(req->content_len - received));
        if (n <= 0) { free(body); return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "upload interrupted"); }
        received += n;
    }
    cJSON *root = cJSON_Parse(body);
    free(body);
    badge_profile_t profile;
    if (!root || !profile_from_json(&profile, root)) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid profile fields");
    }
    /* Credentials belong to the computer companion; do not persist wallet
     * fields submitted by older portal clients. */
    cJSON_DeleteItemFromObjectCaseSensitive(root, "wallet_base_url");
    cJSON_DeleteItemFromObjectCaseSensitive(root, "wallet_api_key");
    cJSON_DeleteItemFromObjectCaseSensitive(root, "wallet_multiplier");
    cJSON_DeleteItemFromObjectCaseSensitive(root, "wallet_clear_key");
    char *normalized = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!normalized) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "memory");
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("badge", NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        err = nvs_set_str(nvs, PROFILE_KEY, normalized);
        if (err == ESP_OK) err = nvs_set_u8(nvs, "profile_ok", 1);
        if (err == ESP_OK) err = nvs_commit(nvs);
        nvs_close(nvs);
    }
    cJSON_free(normalized);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "save failed");
    xSemaphoreTake(s_profile_mutex, portMAX_DELAY);
    s_profile = profile;
    s_profile_saved = true;
    xSemaphoreGive(s_profile_mutex);
    esp_err_t response_err = httpd_resp_sendstr(req, "ok");
    ESP_LOGI(TAG, "profile save response: %s free=%u largest=%u stack=%u",
             esp_err_to_name(response_err), (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    if (s_changed_cb) s_changed_cb();
    return response_err;
}

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)data;
    if (base == WIFI_EVENT && id == WIFI_EVENT_AP_START) {
        esp_netif_ip_info_t ip = {0};
        esp_netif_dhcp_status_t dhcp = ESP_NETIF_DHCP_INIT;
        esp_err_t ip_err = s_ap_netif ? esp_netif_get_ip_info(s_ap_netif, &ip) : ESP_FAIL;
        esp_err_t dhcp_err = s_ap_netif ? esp_netif_dhcps_get_status(s_ap_netif, &dhcp) : ESP_FAIL;
        if (ip_err == ESP_OK && dhcp_err == ESP_OK) {
            ESP_LOGI(TAG, "AP started at " IPSTR " gateway " IPSTR " DHCP state=%d",
                     IP2STR(&ip.ip), IP2STR(&ip.gw), (int)dhcp);
        } else {
            ESP_LOGE(TAG, "AP started but IP/DHCP state query failed: ip=%s dhcp=%s",
                     esp_err_to_name(ip_err), esp_err_to_name(dhcp_err));
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STACONNECTED) {
        ESP_LOGI(TAG, "A phone joined the provisioning hotspot; DHCP lease should follow");
    }
    bool changed = false;
    if (s_profile_mutex) xSemaphoreTake(s_profile_mutex, portMAX_DELAY);
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP && !s_station_connected) {
        s_station_connected = true;
        changed = true;
        configure_sta_dns_fallback();
    }
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED && s_station_connected) {
        s_station_connected = false;
        changed = true;
    }
    if (s_profile_mutex) xSemaphoreGive(s_profile_mutex);
    if (changed && s_changed_cb) s_changed_cb();
}

static esp_err_t wifi_scan_get(httpd_req_t *req)
{
    wifi_mode_t mode;
    esp_err_t err = esp_wifi_get_mode(&mode);
    if (err == ESP_OK && mode == WIFI_MODE_AP) {
        err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi scan mode setup failed: %s", esp_err_to_name(err));
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        return httpd_resp_sendstr(req, "scan unavailable; retry in a moment");
    }
    wifi_scan_config_t scan = {
        .show_hidden = false,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        .scan_time = { .active = { .min = 100, .max = 250 } },
    };
    err = esp_wifi_scan_start(&scan, true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi scan failed: %s", esp_err_to_name(err));
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        return httpd_resp_sendstr(req, "scan unavailable; retry in a moment");
    }
    uint16_t count = 0;
    err = esp_wifi_scan_get_ap_num(&count);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                                  "scan results unavailable");
    if (count > 24) count = 24;
    wifi_ap_record_t records[24];
    uint16_t capacity = count;
    if (count && (err = esp_wifi_scan_get_ap_records(&capacity, records)) != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "scan results unavailable");
    cJSON *array = cJSON_CreateArray();
    if (!array) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "memory");
    for (uint16_t i = 0; i < capacity; ++i) {
        if (!records[i].ssid[0]) continue;
        cJSON *network = cJSON_CreateObject();
        if (!network) { cJSON_Delete(array); return httpd_resp_send_err(req,
            HTTPD_500_INTERNAL_SERVER_ERROR, "memory"); }
        cJSON_AddStringToObject(network, "ssid", (const char *)records[i].ssid);
        cJSON_AddNumberToObject(network, "rssi", records[i].rssi);
        cJSON_AddItemToArray(array, network);
    }
    char *json = cJSON_PrintUnformatted(array);
    cJSON_Delete(array);
    if (!json) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "memory");
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    esp_err_t response_err = httpd_resp_sendstr(req, json);
    cJSON_free(json);
    return response_err;
}

static esp_err_t network_post(httpd_req_t *req)
{
    ESP_LOGI(TAG, "network save begin: free=%u largest=%u stack=%u",
             (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    if (req->content_len == 0 || req->content_len > 256)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid network settings");
    char body[257] = {0};
    size_t received = 0;
    while (received < req->content_len) {
        int n = httpd_req_recv(req, body + received, (int)(req->content_len - received));
        if (n <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "upload interrupted");
        received += (size_t)n;
    }
    cJSON *root = cJSON_Parse(body);
    const cJSON *ssid = root ? cJSON_GetObjectItemCaseSensitive(root, "ssid") : NULL;
    const cJSON *password = root ? cJSON_GetObjectItemCaseSensitive(root, "password") : NULL;
    const cJSON *place = root ? cJSON_GetObjectItemCaseSensitive(root, "place") : NULL;
    if (!cJSON_IsString(ssid) || !cJSON_IsString(password) || !cJSON_IsString(place) ||
        strlen(ssid->valuestring) > 32 || strlen(password->valuestring) > 64 ||
        strlen(place->valuestring) > 47) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid network fields");
    }
    if (s_profile_mutex) xSemaphoreTake(s_profile_mutex, portMAX_DELAY);
    bool same_ssid = strcmp(s_wifi_ssid, ssid->valuestring) == 0;
    bool keep_password = password->valuestring[0] == '\0' && same_ssid;
    bool needs_connect = badge_network_needs_connect(s_wifi_ssid, s_wifi_password,
        ssid->valuestring, password->valuestring, s_station_connected);
    strlcpy(s_wifi_ssid, ssid->valuestring, sizeof(s_wifi_ssid));
    if (!keep_password)
        strlcpy(s_wifi_password, password->valuestring, sizeof(s_wifi_password));
    strlcpy(s_weather_place, place->valuestring, sizeof(s_weather_place));
    if (s_profile_mutex) xSemaphoreGive(s_profile_mutex);
    cJSON_Delete(root);
    nvs_handle_t nvs;
    const bool network_saved = s_wifi_ssid[0] != '\0' && s_weather_place[0] != '\0';
    esp_err_t err = nvs_open("badge_net", NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        err = nvs_set_str(nvs, "ssid", s_wifi_ssid);
        if (err == ESP_OK) err = nvs_set_str(nvs, "password", s_wifi_password);
        if (err == ESP_OK) err = nvs_set_str(nvs, "place", s_weather_place);
        if (err == ESP_OK) err = nvs_set_u8(nvs, "setup_ok", network_saved ? 1 : 0);
        if (err == ESP_OK) err = nvs_commit(nvs);
        nvs_close(nvs);
    }
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "save failed");
    if (s_profile_mutex) xSemaphoreTake(s_profile_mutex, portMAX_DELAY);
    s_network_saved = network_saved;
    if (s_profile_mutex) xSemaphoreGive(s_profile_mutex);
    esp_err_t response_err = httpd_resp_sendstr(req, "ok");
    ESP_LOGI(TAG, "network save response: %s reconnect=%d",
             esp_err_to_name(response_err), (int)needs_connect);
    if (s_changed_cb) s_changed_cb();
    if (s_wifi_ssid[0] && s_wifi_enabled && needs_connect) {
        wifi_config_t sta = {0};
        strlcpy((char *)sta.sta.ssid, s_wifi_ssid, sizeof(sta.sta.ssid));
        strlcpy((char *)sta.sta.password, s_wifi_password, sizeof(sta.sta.password));
        /* The first-boot portal starts in AP-only mode. Switch to APSTA only
         * after valid credentials have been saved, so an empty STA config
         * cannot prevent the provisioning hotspot from starting. */
        err = esp_wifi_set_mode(WIFI_MODE_APSTA);
        if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_STA, &sta);
        (void)esp_wifi_disconnect();
        if (err == ESP_OK) err = esp_wifi_connect();
        if (err != ESP_OK) ESP_LOGW(TAG, "Station connect request failed: %s", esp_err_to_name(err));
    }
    return response_err;
}

static esp_err_t register_uri(httpd_handle_t server, const char *uri,
                              httpd_method_t method, esp_err_t (*handler)(httpd_req_t *))
{
    httpd_uri_t config = { .uri = uri, .method = method, .handler = handler };
    return httpd_register_uri_handler(server, &config);
}

/* 手机连上没有外网的热点时会探测 generate_204 等地址；返回 302 指向配网页，
 * 系统就会弹出"登录网络"提示，而不是判定为无网络后自动切回移动数据。 */
static esp_err_t portal_redirect_get(httpd_req_t *req)
{
    (void)req;
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t web_start(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_uri_handlers = 16;
    // BLE 先启动后内部堆更紧：把 HTTP 服务的栈/并发 socket 收敛，
    // 并允许 LRU 回收，避免 httpd_start() 因分配失败导致"能连热点但打不开网页"。
    config.stack_size = 5120;
    config.max_open_sockets = 4;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 30;
    config.send_wait_timeout = 30;
    ESP_LOGI(TAG, "web_start: free=%u largest=%u",
             (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    esp_err_t err = httpd_start(&s_server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        return err;
    }
    if ((err = register_uri(s_server, "/", HTTP_GET, root_get)) != ESP_OK ||
        (err = register_uri(s_server, "/api/status", HTTP_GET, status_get)) != ESP_OK ||
        (err = register_uri(s_server, "/api/avatar", HTTP_GET, avatar_get)) != ESP_OK ||
        (err = register_uri(s_server, "/api/avatar", HTTP_POST, avatar_post)) != ESP_OK ||
        (err = register_uri(s_server, "/api/qr", HTTP_GET, qr_get)) != ESP_OK ||
        (err = register_uri(s_server, "/api/qr", HTTP_POST, qr_post)) != ESP_OK ||
        (err = register_uri(s_server, "/api/logo", HTTP_GET, logo_get)) != ESP_OK ||
        (err = register_uri(s_server, "/api/logo", HTTP_POST, logo_post)) != ESP_OK ||
        (err = register_uri(s_server, "/api/config", HTTP_POST, config_post)) != ESP_OK ||
        (err = register_uri(s_server, "/api/network", HTTP_POST, network_post)) != ESP_OK ||
        (err = register_uri(s_server, "/api/wifi-scan", HTTP_GET, wifi_scan_get)) != ESP_OK ||
        (err = register_uri(s_server, "/api/time", HTTP_POST, time_post)) != ESP_OK ||
        (err = register_uri(s_server, "/*", HTTP_GET, portal_redirect_get)) != ESP_OK) {
        httpd_stop(s_server);
        s_server = NULL;
    }
    return err;
}

static esp_err_t wifi_start(void)
{
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    s_ap_netif = esp_netif_create_default_wifi_ap();
    s_sta_netif = esp_netif_create_default_wifi_sta();
    if (!s_ap_netif || !s_sta_netif) return ESP_FAIL;

    /* Keep the phone-facing interface deterministic. The default netif uses
     * these values too, but setting them here makes the address/DHCP contract
     * explicit and avoids inheriting a stale netif configuration after a
     * partial restart. */
    esp_netif_ip_info_t ap_ip = {
        .ip = { .addr = ESP_IP4TOADDR(192, 168, 4, 1) },
        .gw = { .addr = ESP_IP4TOADDR(192, 168, 4, 1) },
        .netmask = { .addr = ESP_IP4TOADDR(255, 255, 255, 0) },
    };
    esp_err_t dhcp_err = esp_netif_dhcps_stop(s_ap_netif);
    if (dhcp_err != ESP_OK && dhcp_err != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) {
        ESP_LOGE(TAG, "AP DHCP stop failed: %s", esp_err_to_name(dhcp_err));
        return dhcp_err;
    }
    if ((err = esp_netif_set_ip_info(s_ap_netif, &ap_ip)) != ESP_OK ||
        (err = esp_netif_dhcps_start(s_ap_netif)) != ESP_OK) {
        ESP_LOGE(TAG, "AP IP/DHCP setup failed: %s", esp_err_to_name(err));
        return err;
    }
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    if ((err = esp_wifi_init(&init)) != ESP_OK) return err;
    wifi_config_t ap = { 0 };
    memcpy(ap.ap.ssid, "cityumacau_passport", sizeof("cityumacau_passport") - 1);
    memcpy(ap.ap.password, "12345678", sizeof("12345678") - 1);
    ap.ap.ssid_len = sizeof("cityumacau_passport") - 1;
    ap.ap.channel = 1;
    ap.ap.max_connection = 4;
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    wifi_config_t sta = { 0 };
    const bool connect_sta = s_setup_completed && s_wifi_ssid[0] && s_wifi_enabled;
    if (connect_sta) {
        strlcpy((char *)sta.sta.ssid, s_wifi_ssid, sizeof(sta.sta.ssid));
        strlcpy((char *)sta.sta.password, s_wifi_password, sizeof(sta.sta.password));
    }
    // 顺序很重要：esp_wifi_init() 之后模式是 WIFI_MODE_NULL，此时对 STA/AP 调
    // esp_wifi_set_config() 会返回 ESP_ERR_WIFI_MODE（0x3005），热点就起不来。
    // 必须先 set_mode(WIFI_MODE_APSTA)，再写两个接口的配置，最后 start。
    if ((err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL)) != ESP_OK ||
        (err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL)) != ESP_OK ||
        (err = esp_wifi_set_mode(connect_sta ? WIFI_MODE_APSTA : WIFI_MODE_AP)) != ESP_OK ||
        (connect_sta && (err = esp_wifi_set_config(WIFI_IF_STA, &sta)) != ESP_OK) ||
        (err = esp_wifi_set_config(WIFI_IF_AP, &ap)) != ESP_OK ||
        (err = esp_wifi_start()) != ESP_OK) return err;
    esp_netif_ip_info_t actual_ap_ip = {0};
    if (esp_netif_get_ip_info(s_ap_netif, &actual_ap_ip) == ESP_OK) {
        ESP_LOGI(TAG, "SoftAP netif " IPSTR "/" IPSTR,
                 IP2STR(&actual_ap_ip.ip), IP2STR(&actual_ap_ip.netmask));
    } else {
        ESP_LOGE(TAG, "Could not read SoftAP IP information");
        return ESP_FAIL;
    }
    if (connect_sta) (void)esp_wifi_connect();
    return ESP_OK;
}

/* 合并镜像从 0x0 写入时会把 0x9000-0x10000 的 NVS 区填成 0xFF，
 * 首次 nvs_flash_init() 会返回 ESP_ERR_NVS_NO_FREE_PAGES。以前这里直接
 * return ESP_FAIL，表现为"热点启动失败"且无法恢复。擦除重建即可。 */
static esp_err_t nvs_init_or_recover(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS needs recovery (%s); erasing and re-initialising",
                 esp_err_to_name(err));
        if ((err = nvs_flash_erase()) != ESP_OK) return err;
        err = nvs_flash_init();
    }
    return err;
}

static void log_portal_health(const char *stage)
{
    ESP_LOGI(TAG, "Portal checkpoint %s: free=%u largest=%u",
             stage, (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}

esp_err_t badge_portal_nvs_init(void)
{
    return nvs_init_or_recover();
}

bool badge_portal_setup_persisted(void)
{
    nvs_handle_t profile, network;
    uint8_t profile_ok = 0, network_ok = 0, setup_done = 0;
    size_t ssid_len = 0, place_len = 0;
    if (nvs_open("badge", NVS_READONLY, &profile) != ESP_OK) return false;
    (void)nvs_get_u8(profile, "profile_ok", &profile_ok);
    nvs_close(profile);
    if (nvs_open("badge_net", NVS_READONLY, &network) != ESP_OK) return false;
    (void)nvs_get_u8(network, "setup_ok", &network_ok);
    (void)nvs_get_u8(network, "setup_done", &setup_done);
    esp_err_t ssid_err = nvs_get_str(network, "ssid", NULL, &ssid_len);
    esp_err_t place_err = nvs_get_str(network, "place", NULL, &place_len);
    nvs_close(network);
    return profile_ok == 1 && network_ok == 1 && setup_done == 1 &&
           ssid_err == ESP_OK && ssid_len > 1 && place_err == ESP_OK && place_len > 1;
}

esp_err_t badge_portal_start(badge_portal_changed_cb_t changed_cb)
{
    s_changed_cb = changed_cb;
    s_profile_mutex = xSemaphoreCreateMutex();
    if (!s_profile_mutex) return ESP_ERR_NO_MEM;
    if (nvs_init_or_recover() != ESP_OK) return ESP_FAIL;
    log_portal_health("nvs-ready");
    cJSON *root = cJSON_Parse(DEFAULT_PROFILE);
    if (!root || !profile_from_json(&s_profile, root)) {
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    cJSON_Delete(root);
    esp_err_t storage_err = spiffs_start();
    if (storage_err != ESP_OK) ESP_LOGE(TAG, "Avatar storage unavailable: %s", esp_err_to_name(storage_err));
    log_portal_health("storage-ready");
    nvs_handle_t profile_nvs;
    if (nvs_open("badge", NVS_READONLY, &profile_nvs) == ESP_OK) {
        uint8_t saved = 0;
        (void)nvs_get_u8(profile_nvs, "profile_ok", &saved);
        s_profile_saved = saved == 1;
        nvs_close(profile_nvs);
    }
    nvs_handle_t network_nvs;
    if (nvs_open("badge_net", NVS_READONLY, &network_nvs) == ESP_OK) {
        size_t size = sizeof(s_wifi_ssid);
        (void)nvs_get_str(network_nvs, "ssid", s_wifi_ssid, &size);
        size = sizeof(s_wifi_password);
        (void)nvs_get_str(network_nvs, "password", s_wifi_password, &size);
        size = sizeof(s_weather_place);
        (void)nvs_get_str(network_nvs, "place", s_weather_place, &size);
        uint8_t saved = 0;
        (void)nvs_get_u8(network_nvs, "setup_ok", &saved);
        s_network_saved = saved == 1 && s_wifi_ssid[0] != '\0' &&
                          s_weather_place[0] != '\0';
        saved = 0;
        (void)nvs_get_u8(network_nvs, "setup_done", &saved);
        s_setup_completed = saved == 1 && s_profile_saved && s_network_saved;
        nvs_close(network_nvs);
    }
    if (!s_weather_place[0]) strlcpy(s_weather_place, "澳门", sizeof(s_weather_place));
    esp_err_t err = wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "wifi_start failed: %s", esp_err_to_name(err));
        return err;
    }
    log_portal_health("wifi-ready");
    err = web_start();
    if (err != ESP_OK) {
        // 刚起完 Wi-Fi 时堆里可能还有未回收的临时块，稍等再试一次。
        ESP_LOGW(TAG, "web_start retry in 300 ms (err=%s)", esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(300));
        err = web_start();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "portal web failed: %s", esp_err_to_name(err));
        return err;
    }
    log_portal_health("http-ready");
    ESP_LOGI(TAG, "SoftAP active at http://192.168.4.1");
    return ESP_OK;
}

bool badge_portal_setup_complete(void)
{
    if (!s_profile_mutex ||
        xSemaphoreTake(s_profile_mutex, pdMS_TO_TICKS(50)) != pdTRUE) return false;
    const bool complete = s_profile_saved && s_network_saved && s_station_connected;
    xSemaphoreGive(s_profile_mutex);
    return complete;
}

bool badge_portal_setup_was_completed(void)
{
    if (!s_profile_mutex ||
        xSemaphoreTake(s_profile_mutex, pdMS_TO_TICKS(50)) != pdTRUE) return false;
    const bool complete = s_setup_completed;
    xSemaphoreGive(s_profile_mutex);
    return complete;
}

void badge_portal_mark_setup_completed(void)
{
    nvs_handle_t nvs;
    if (nvs_open("badge_net", NVS_READWRITE, &nvs) != ESP_OK) return;
    esp_err_t err = nvs_set_u8(nvs, "setup_done", 1);
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Could not persist completed setup state");
        return;
    }
    if (s_profile_mutex) xSemaphoreTake(s_profile_mutex, portMAX_DELAY);
    s_setup_completed = true;
    if (s_profile_mutex) xSemaphoreGive(s_profile_mutex);
}

void badge_portal_set_weather_status(const char *text, bool ready)
{
    if (s_profile_mutex) xSemaphoreTake(s_profile_mutex, portMAX_DELAY);
    strlcpy(s_weather_status, text && text[0] ? text : "等待天气",
            sizeof(s_weather_status));
    s_weather_status_ready = ready;
    if (s_profile_mutex) xSemaphoreGive(s_profile_mutex);
}

void badge_portal_get_profile(badge_profile_t *profile)
{
    if (!profile || !s_profile_mutex) return;
    xSemaphoreTake(s_profile_mutex, portMAX_DELAY);
    *profile = s_profile;
    xSemaphoreGive(s_profile_mutex);
}

const uint8_t *badge_portal_avatar(void)
{
    return s_avatar;
}

bool badge_portal_has_avatar(void)
{
    return s_has_avatar;
}

bool badge_portal_has_qr(void)
{
    return s_has_qr;
}

bool badge_portal_get_weather_place(char *location, size_t capacity, bool *connected)
{
    if (!s_profile_mutex ||
        xSemaphoreTake(s_profile_mutex, pdMS_TO_TICKS(50)) != pdTRUE) {
        if (location && capacity) location[0] = '\0';
        if (connected) *connected = false;
        return false;
    }
    if (location && capacity) strlcpy(location, s_weather_place, capacity);
    if (connected) *connected = s_station_connected;
    xSemaphoreGive(s_profile_mutex);
    return true;
}

esp_err_t badge_portal_set_wifi_enabled(bool enabled)
{
    s_wifi_enabled = enabled;
    if (!s_server) return ESP_ERR_INVALID_STATE;
    if (!s_setup_completed) return esp_wifi_set_mode(WIFI_MODE_AP);
    if (!enabled) {
        if (s_profile_mutex) xSemaphoreTake(s_profile_mutex, portMAX_DELAY);
        s_station_connected = false;
        if (s_profile_mutex) xSemaphoreGive(s_profile_mutex);
        (void)esp_wifi_disconnect();
        return esp_wifi_set_mode(WIFI_MODE_AP);
    }
    if (!s_wifi_ssid[0]) return esp_wifi_set_mode(WIFI_MODE_AP);
    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err == ESP_OK && s_wifi_ssid[0]) err = esp_wifi_connect();
    return err;
}
