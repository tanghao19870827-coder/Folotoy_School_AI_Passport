#include "badge_pc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include <string.h>

static badge_pc_snapshot_t s_pc;
static int64_t s_updated;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

bool badge_pc_receive(const uint8_t *p, size_t size)
{
    if (!p || size != BADGE_PC_PACKET_SIZE || memcmp(p, "PC", 2) || p[2] != 1 ||
        p[3] > 100 || p[4] > 100 || (p[5] > 100 && p[5] != 255) ||
        (p[6] > 100 && p[6] != 255)) return false;
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    if (!s_updated || now - s_updated > 12000000) s_pc.count = 0;
    s_pc.cpu = p[3]; s_pc.ram = p[4]; s_pc.gpu = p[5]; s_pc.disk = p[6];
    s_pc.ram_used = le16(p + 7); s_pc.ram_total = le16(p + 9);
    s_pc.vram_used = le16(p + 11); s_pc.vram_total = le16(p + 13);
    s_pc.vram = s_pc.vram_total && s_pc.vram_used != UINT16_MAX
        ? (uint8_t)(((uint32_t)s_pc.vram_used * 100U + s_pc.vram_total / 2U) /
                     s_pc.vram_total)
        : 255;
    s_pc.rx = le16(p + 15); s_pc.tx = le16(p + 17);
    if (s_pc.count == BADGE_PC_SAMPLES) {
        memmove(s_pc.cpu_history, s_pc.cpu_history + 1, BADGE_PC_SAMPLES - 1);
        memmove(s_pc.ram_history, s_pc.ram_history + 1, BADGE_PC_SAMPLES - 1);
        memmove(s_pc.gpu_history, s_pc.gpu_history + 1, BADGE_PC_SAMPLES - 1);
        memmove(s_pc.vram_history, s_pc.vram_history + 1, BADGE_PC_SAMPLES - 1);
        --s_pc.count;
    }
    s_pc.cpu_history[s_pc.count] = s_pc.cpu;
    s_pc.ram_history[s_pc.count] = s_pc.ram;
    s_pc.gpu_history[s_pc.count] = s_pc.gpu;
    s_pc.vram_history[s_pc.count++] = s_pc.vram;
    s_updated = now;
    portEXIT_CRITICAL(&s_lock);
    return true;
}

void badge_pc_disconnect(void)
{
    portENTER_CRITICAL(&s_lock);
    s_updated = 0;
    portEXIT_CRITICAL(&s_lock);
}

void badge_pc_snapshot(badge_pc_snapshot_t *out)
{
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    *out = s_pc;
    out->live = s_updated && now - s_updated < 12000000;
    portEXIT_CRITICAL(&s_lock);
}
