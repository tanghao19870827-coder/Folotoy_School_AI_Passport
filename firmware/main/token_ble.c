#include "token_ble.h"
#include "token_pairing.h"
#include "badge_pc.h"
#include "badge_wallet.h"
#include "bsp_display.h"
#include "nimble/nimble_npl.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "host/ble_hs.h"
#include "host/ble_sm.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
void ble_store_config_init(void);
static const char *TAG = "token_ble";
static const ble_uuid128_t s_service = BLE_UUID128_INIT(0x01,0x10,0xbb,0x9c,0x24,0xb0,0x49,0xa7,0x65,0x4d,0x43,0x7a,0x01,0x00,0xd0,0xf2);
static const ble_uuid128_t s_rx_uuid = BLE_UUID128_INIT(0x01,0x10,0xbb,0x9c,0x24,0xb0,0x49,0xa7,0x65,0x4d,0x43,0x7a,0x02,0x00,0xd0,0xf2);
static const ble_uuid128_t s_ack_uuid = BLE_UUID128_INIT(0x01,0x10,0xbb,0x9c,0x24,0xb0,0x49,0xa7,0x65,0x4d,0x43,0x7a,0x03,0x00,0xd0,0xf2);
static const ble_uuid128_t s_pc_uuid = BLE_UUID128_INIT(0x01,0x10,0xbb,0x9c,0x24,0xb0,0x49,0xa7,0x65,0x4d,0x43,0x7a,0x04,0x00,0xd0,0xf2);
static const ble_uuid128_t s_wallet_uuid = BLE_UUID128_INIT(0x01,0x10,0xbb,0x9c,0x24,0xb0,0x49,0xa7,0x65,0x4d,0x43,0x7a,0x05,0x00,0xd0,0xf2);
static atomic_int s_link;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static token_pairing_t s_pair = {.code = TOKEN_NO_PASSKEY};
static uint8_t s_addr_type;
static char s_name[24];
static token_receiver_t s_receiver;
static atomic_bool s_enabled = true;
static atomic_bool s_synced;
static struct ble_npl_event s_control;
static uint16_t s_connection = BLE_HS_CONN_HANDLE_NONE;
static token_snapshot_t s_snapshot;
static atomic_bool s_has_data;
static uint8_t s_ack[5] = {0,0,0,0,255};
static bool s_ready;

bool token_ble_pairing(void)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux); bool open = token_pairing_open_at(&s_pair, now); portEXIT_CRITICAL(&s_mux);
    return open;
}
void token_ble_pair_window(void)
{
    int64_t now = esp_timer_get_time(); unsigned random = esp_random();
    portENTER_CRITICAL(&s_mux); token_pairing_open(&s_pair, now, random); portEXIT_CRITICAL(&s_mux);
    ESP_LOGI(TAG, "Physical pairing window opened; screen code ready");
}
int token_ble_link(void) { return atomic_load(&s_link); }
bool token_ble_ready(void) { return atomic_load(&s_synced); }
unsigned token_ble_passkey(void)
{
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux); unsigned code = token_pairing_visible(&s_pair, now); portEXIT_CRITICAL(&s_mux);
    return code;
}
void token_ble_receipt(uint32_t seq, uint8_t status)
{
    portENTER_CRITICAL(&s_mux);
    for (unsigned i = 0; i < 4; ++i) s_ack[i] = seq >> (i * 8);
    s_ack[4] = status;
    portEXIT_CRITICAL(&s_mux);
}
static bool take_packet(uint8_t *out)
{
    /* Ready locks the producer out until the one consumer finishes copying. */
    portENTER_CRITICAL(&s_mux); bool ready = s_ready; portEXIT_CRITICAL(&s_mux);
    if (!ready) return false;
    memcpy(out, s_receiver.bytes, TOKEN_PACKET_SIZE);
    portENTER_CRITICAL(&s_mux); s_ready = false; portEXIT_CRITICAL(&s_mux);
    return true;
}
static int access_cb(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctx, void *arg)
{
    (void)attr;
    struct ble_gap_conn_desc desc;
    if (ble_gap_conn_find(conn, &desc) || !desc.sec_state.encrypted || !desc.sec_state.authenticated || desc.sec_state.key_size != 16)
        return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    if (!atomic_load(&s_enabled)) return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    if (arg == (void *)2) {
        uint8_t metrics[BADGE_PC_PACKET_SIZE];
        uint16_t len = 0;
        if (OS_MBUF_PKTLEN(ctx->om) != sizeof(metrics) ||
            ble_hs_mbuf_to_flat(ctx->om, metrics, sizeof(metrics), &len) ||
            !badge_pc_receive(metrics, len)) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        return 0;
    }
    if (arg == (void *)3) {
        uint8_t wallet[BADGE_WALLET_PACKET_SIZE];
        uint16_t len = 0;
        if (OS_MBUF_PKTLEN(ctx->om) != sizeof(wallet) ||
            ble_hs_mbuf_to_flat(ctx->om, wallet, sizeof(wallet), &len) ||
            !badge_wallet_receive(wallet, len)) {
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        }
        return 0;
    }
    if (arg) {
        uint8_t ack[5];
        portENTER_CRITICAL(&s_mux); memcpy(ack, s_ack, 5); portEXIT_CRITICAL(&s_mux);
        return os_mbuf_append(ctx->om, ack, 5) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
    }
    uint16_t len = OS_MBUF_PKTLEN(ctx->om);
    uint8_t chunk[256];
    if (len > sizeof(chunk) || len <= 6) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    portENTER_CRITICAL(&s_mux); bool busy = s_ready; portEXIT_CRITICAL(&s_mux);
    if (busy) return BLE_ATT_ERR_INSUFFICIENT_RES;
    if (ble_hs_mbuf_to_flat(ctx->om, chunk, sizeof(chunk), &len)) return BLE_ATT_ERR_UNLIKELY;
    int result = token_receive(&s_receiver, chunk, len);
    if (result < 0) return BLE_ATT_ERR_INVALID_OFFSET;
    if (result == 1) {

        portENTER_CRITICAL(&s_mux); s_ready = true; portEXIT_CRITICAL(&s_mux);
    }
    return 0;
}
static const struct ble_gatt_svc_def s_services[] = {{
    .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &s_service.u,
    .characteristics = (struct ble_gatt_chr_def[]) {
        {.uuid = &s_rx_uuid.u, .access_cb = access_cb,
         .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN},
        {.uuid = &s_ack_uuid.u, .access_cb = access_cb, .arg = (void *)1,
         .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_READ_AUTHEN},
        {.uuid = &s_pc_uuid.u, .access_cb = access_cb, .arg = (void *)2,
         .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN},
        {.uuid = &s_wallet_uuid.u, .access_cb = access_cb, .arg = (void *)3,
         .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN},
        {0}
    }
}, {0}};
static int gap_cb(struct ble_gap_event *e, void *arg);
static void reset_receiver(void)
{
    portENTER_CRITICAL(&s_mux);
    if (!s_ready) s_receiver.active = false;
    portEXIT_CRITICAL(&s_mux);
}

static void advertise(void)
{
    if (!atomic_load(&s_enabled) || ble_gap_adv_active() ||
        s_connection != BLE_HS_CONN_HANDLE_NONE) return;
    struct ble_hs_adv_fields fields = {0};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    /* Put the local name in the primary advertisement. Some Windows BLE
     * backends do not expose scan-response names to discovery filters. */
    fields.name = (const uint8_t *)s_name;
    fields.name_len = strlen(s_name);
    fields.name_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&fields);
    if (rc) { ESP_LOGE(TAG, "advertising fields: %d", rc); return; }
    struct ble_hs_adv_fields scan = {0};
    scan.uuids128 = (ble_uuid128_t *)&s_service;
    scan.num_uuids128 = 1;
    scan.uuids128_is_complete = 1;
    rc = ble_gap_adv_rsp_set_fields(&scan);
    if (rc) { ESP_LOGE(TAG, "scan response: %d", rc); return; }
    struct ble_gap_adv_params params = {0};
    params.conn_mode = BLE_GAP_CONN_MODE_UND; params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    params.itvl_min = 800; params.itvl_max = 1200;
    rc = ble_gap_adv_start(s_addr_type, NULL, BLE_HS_FOREVER, &params, gap_cb, NULL);
    if (rc) ESP_LOGE(TAG, "advertising start: %d", rc);
}
static int gap_cb(struct ble_gap_event *e, void *arg)
{
    (void)arg;
    switch (e->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (e->connect.status) { advertise(); break; }
        s_connection = e->connect.conn_handle;
        atomic_store(&s_link, 1);
        reset_receiver();
        if (!atomic_load(&s_enabled)) {
            ESP_LOGI(TAG, "New peer rejected while BLE is disabled");
            ble_gap_terminate(e->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            break;
        }
        /* Let the central reach SMP. The passkey event below creates a fresh
         * six-digit code when the user has not opened a manual window. This
         * keeps the device discoverable and lets the companion pair directly. */
        {
            int rc = ble_gap_security_initiate(e->connect.conn_handle);
            if (rc && rc != BLE_HS_EALREADY) {
                ESP_LOGW(TAG, "security initiation: %d", rc);
                ble_gap_terminate(e->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            }
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        s_connection = BLE_HS_CONN_HANDLE_NONE;
        badge_pc_disconnect();
        atomic_store(&s_link, 0);
        portENTER_CRITICAL(&s_mux); token_pairing_disconnect(&s_pair); portEXIT_CRITICAL(&s_mux);
        reset_receiver(); advertise(); break;
    case BLE_GAP_EVENT_ENC_CHANGE: {
        struct ble_gap_conn_desc desc;
        if (!e->enc_change.status && !ble_gap_conn_find(e->enc_change.conn_handle, &desc) &&
            desc.sec_state.encrypted && desc.sec_state.authenticated && desc.sec_state.key_size == 16) {
            atomic_store(&s_link, 2);
            portENTER_CRITICAL(&s_mux); token_pairing_authenticated(&s_pair); portEXIT_CRITICAL(&s_mux);
            ESP_LOGI(TAG, "Authenticated encrypted link established");
        } else ble_gap_terminate(e->enc_change.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        break;
    }
    case BLE_GAP_EVENT_PASSKEY_ACTION: {
            int64_t now = esp_timer_get_time();
            const bool display_action = e->passkey.params.action == BLE_SM_IOACT_DISP;
            if (display_action && !token_ble_pairing()) token_ble_pair_window();
            portENTER_CRITICAL(&s_mux);
            unsigned code = token_pairing_start(&s_pair, now, display_action);
            portEXIT_CRITICAL(&s_mux);
            ESP_LOGI(TAG, "Security IO action=%u; display allowed=%d", e->passkey.params.action, code != TOKEN_NO_PASSKEY);
            if (code == TOKEN_NO_PASSKEY) {
                ble_gap_terminate(e->passkey.conn_handle, BLE_ERR_REM_USER_CONN_TERM); break;
            }
            struct ble_sm_io io = {.action = BLE_SM_IOACT_DISP, .passkey = code};
            return ble_sm_inject_io(e->passkey.conn_handle, &io);
    }
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        if (!token_ble_pairing()) return BLE_GAP_REPEAT_PAIRING_IGNORE;
        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(e->repeat_pairing.conn_handle, &desc)) return BLE_GAP_REPEAT_PAIRING_IGNORE;
        return ble_store_util_delete_peer(&desc.peer_id_addr) == 0 ? BLE_GAP_REPEAT_PAIRING_RETRY : BLE_GAP_REPEAT_PAIRING_IGNORE;
    }
    case BLE_GAP_EVENT_ADV_COMPLETE: advertise(); break;
    default: break;
    }
    return 0;
}
static void sync_cb(void)
{
    if (ble_hs_util_ensure_addr(0) || ble_hs_id_infer_auto(0, &s_addr_type)) {
        ESP_LOGE(TAG, "BLE address initialization failed"); return;
    }
    atomic_store(&s_synced, true);
    advertise();
}
static void reset_cb(int reason)
{
    atomic_store(&s_synced, false);
    s_connection = BLE_HS_CONN_HANDLE_NONE;
    badge_pc_disconnect();
    atomic_store(&s_link, 0);
    portENTER_CRITICAL(&s_mux); token_pairing_reset(&s_pair); portEXIT_CRITICAL(&s_mux);
    reset_receiver(); ESP_LOGW(TAG, "host reset %d", reason);
}
static void control_event(struct ble_npl_event *event)
{
    (void)event;
    if (atomic_load(&s_enabled)) {
        advertise();
        return;
    }
    if (ble_gap_adv_active()) (void)ble_gap_adv_stop();
    if (s_connection != BLE_HS_CONN_HANDLE_NONE)
        (void)ble_gap_terminate(s_connection, BLE_ERR_REM_USER_CONN_TERM);
}

void token_ble_enable(bool enabled)
{
    atomic_store(&s_enabled, enabled);
    if (!enabled) {
        portENTER_CRITICAL(&s_mux);
        token_pairing_reset(&s_pair);
        portEXIT_CRITICAL(&s_mux);
    }
    if (atomic_load(&s_synced)) ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_control);
}

static void host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    vTaskDelete(NULL);
}
esp_err_t token_ble_start(void)
{
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) return err;
    uint8_t mac[6]; esp_read_mac(mac, ESP_MAC_BT);
    snprintf(s_name, sizeof(s_name), "CampusBadge-%02X%02X", mac[4], mac[5]);
    ble_svc_gap_init(); ble_svc_gatt_init(); ble_svc_gap_device_name_set(s_name);
    ble_hs_cfg.sync_cb = sync_cb; ble_hs_cfg.reset_cb = reset_cb;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_DISP_ONLY;
    ble_hs_cfg.sm_bonding = 1; ble_hs_cfg.sm_mitm = 1; ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_store_config_init();
    ble_att_set_preferred_mtu(247);
    int rc = ble_gatts_count_cfg(s_services);
    if (!rc) rc = ble_gatts_add_svcs(s_services);
    if (rc) { nimble_port_deinit(); return ESP_FAIL; }
    ble_npl_event_init(&s_control, control_event, NULL);
    /* The ESP-IDF wrapper ignores task allocation failure.  Check it here so
     * the UI can report a failed start instead of a fictitious enabled state. */
    if (xTaskCreatePinnedToCore(host_task, "nimble_host", NIMBLE_HS_STACK_SIZE,
                               NULL, configMAX_PRIORITIES - 4, NULL,
                               NIMBLE_CORE) != pdPASS) {
        (void)nimble_port_deinit();
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "Campus badge BLE ready");
    return ESP_OK;
}


bool token_ble_has_data(void) { return atomic_load(&s_has_data); }
const token_snapshot_t *token_ble_snapshot(void) { return &s_snapshot; }

static const char *const TOKEN_CACHE = "/spiffs/token.dat";
static const char *const TOKEN_TEMP = "/spiffs/token.tmp";
static const char *const TOKEN_BACKUP = "/spiffs/token.bak";

void token_ble_load_cache(void)
{
    const char *paths[] = {TOKEN_CACHE, TOKEN_BACKUP};
    uint8_t *packet = malloc(TOKEN_PACKET_SIZE);
    if (!packet) return;
    for (unsigned i = 0; i < 2; ++i) {
        FILE *file = fopen(paths[i], "rb");
        if (!file) continue;
        const bool complete = fread(packet, 1, TOKEN_PACKET_SIZE, file) == TOKEN_PACKET_SIZE;
        fclose(file);
        if (complete && token_decode(packet, TOKEN_PACKET_SIZE, &s_snapshot)) {
            atomic_store(&s_has_data, true);
            if (i == 1) {
                remove(TOKEN_CACHE);
                (void)rename(TOKEN_BACKUP, TOKEN_CACHE);
            }
            break;
        }
    }
    free(packet);
}

void token_ble_poll(void)
{
    portENTER_CRITICAL(&s_mux);
    bool ready = s_ready;
    portEXIT_CRITICAL(&s_mux);
    if (!ready) return;
    uint8_t *packet = malloc(TOKEN_PACKET_SIZE);
    if (!packet) {
        token_ble_receipt(s_receiver.sequence, 2);
        portENTER_CRITICAL(&s_mux);
        s_ready = false;
        portEXIT_CRITICAL(&s_mux);
        return;
    }
    if (!take_packet(packet)) { free(packet); return; }
    uint32_t seq = 0;
    for (unsigned i = 0; i < 4; ++i) seq |= (uint32_t)packet[4 + i] << (8 * i);
    bool valid = false;
    if (bsp_lvgl_lock(150)) {
        valid = token_decode(packet, TOKEN_PACKET_SIZE, &s_snapshot);
        if (valid) atomic_store(&s_has_data, true);
        bsp_lvgl_unlock();
    }
    if (valid) {
        FILE *file = fopen(TOKEN_TEMP, "wb");
        if (file) {
            bool written = fwrite(packet, 1, TOKEN_PACKET_SIZE, file) == TOKEN_PACKET_SIZE;
            if (fclose(file) != 0) written = false;
            if (written) {
                remove(TOKEN_BACKUP);
                bool archived = rename(TOKEN_CACHE, TOKEN_BACKUP) == 0;
                if (rename(TOKEN_TEMP, TOKEN_CACHE) == 0) remove(TOKEN_BACKUP);
                else if (archived) (void)rename(TOKEN_BACKUP, TOKEN_CACHE);
            }
            remove(TOKEN_TEMP);
        }
    }
    token_ble_receipt(seq, valid ? 0 : 1);
    free(packet);
}
