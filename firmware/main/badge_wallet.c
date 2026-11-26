#include "badge_wallet.h"

#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

#include <string.h>

static badge_wallet_snapshot_t s_snapshot = {
    .status = BADGE_WALLET_NO_KEY,
    .message = "电脑伴侣未同步 Key 钱包",
};
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static uint32_t crc32(const uint8_t *data, size_t size)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int)(crc & 1u));
    }
    return ~crc;
}

static uint32_t read_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t read_u64(const uint8_t *p)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i) value |= (uint64_t)p[i] << (8u * i);
    return value;
}

static void copy_text(char *out, size_t capacity, const uint8_t *in, size_t width)
{
    if (!out || capacity == 0) return;
    const size_t count = width < capacity - 1 ? width : capacity - 1;
    if (count) memcpy(out, in, count);
    out[count] = '\0';
}

bool badge_wallet_receive(const uint8_t *data, size_t size)
{
    if (!data || size != BADGE_WALLET_PACKET_SIZE ||
        memcmp(data, "WAL1", 4) != 0 ||
        read_u32(data + BADGE_WALLET_PACKET_SIZE - 4) !=
            crc32(data, BADGE_WALLET_PACKET_SIZE - 4)) {
        return false;
    }

    const uint8_t status = data[8];
    const uint8_t model_count = data[9];
    if (status > BADGE_WALLET_NO_KEY || model_count > BADGE_WALLET_MODEL_COUNT)
        return false;

    badge_wallet_snapshot_t next = {0};
    next.configured = status != BADGE_WALLET_NO_KEY;
    next.has_data = status == BADGE_WALLET_READY;
    next.available = next.has_data;
    next.status = status;
    next.model_count = model_count;
    next.updated_epoch = (int64_t)read_u64(data + 12);
    next.balance_minor = (int64_t)read_u64(data + 20);
    next.converted_minor = (int64_t)read_u64(data + 28);
    next.total_cost_minor = (int64_t)read_u64(data + 36);
    copy_text(next.currency, sizeof(next.currency), data + 48, 4);
    copy_text(next.provider, sizeof(next.provider), data + 52,
              BADGE_WALLET_PROVIDER_NAME);
    for (unsigned i = 0; i < BADGE_WALLET_MODEL_COUNT; ++i) {
        copy_text(next.models[i], sizeof(next.models[i]),
                  data + 72 + i * BADGE_WALLET_MODEL_NAME,
                  BADGE_WALLET_MODEL_NAME);
    }
    if (status == BADGE_WALLET_READY) {
        strlcpy(next.message, "电脑伴侣已同步", sizeof(next.message));
    } else if (status == BADGE_WALLET_ERROR) {
        strlcpy(next.message, "Key 钱包查询失败", sizeof(next.message));
    } else if (status == BADGE_WALLET_NO_KEY) {
        strlcpy(next.message, "请在电脑伴侣中设置 API Key", sizeof(next.message));
    } else {
        strlcpy(next.message, "等待电脑伴侣查询", sizeof(next.message));
    }

    portENTER_CRITICAL(&s_lock);
    s_snapshot = next;
    portEXIT_CRITICAL(&s_lock);
    return true;
}

void badge_wallet_clear(void)
{
    portENTER_CRITICAL(&s_lock);
    memset(&s_snapshot, 0, sizeof(s_snapshot));
    s_snapshot.status = BADGE_WALLET_NO_KEY;
    strlcpy(s_snapshot.message, "电脑伴侣未同步 Key 钱包", sizeof(s_snapshot.message));
    portEXIT_CRITICAL(&s_lock);
}

void badge_wallet_snapshot(badge_wallet_snapshot_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_lock);
    *out = s_snapshot;
    portEXIT_CRITICAL(&s_lock);
}
