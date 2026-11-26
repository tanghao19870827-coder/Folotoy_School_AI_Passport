#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    BADGE_WALLET_MODEL_COUNT = 4,
    BADGE_WALLET_MODEL_NAME = 20,
    BADGE_WALLET_PROVIDER_NAME = 20,
    BADGE_WALLET_PACKET_SIZE = 156,
};

typedef enum {
    BADGE_WALLET_WAITING = 0,
    BADGE_WALLET_READY = 1,
    BADGE_WALLET_ERROR = 2,
    BADGE_WALLET_NO_KEY = 3,
} badge_wallet_status_t;

typedef struct {
    bool configured;
    bool has_data;
    bool available;
    uint8_t status;
    uint8_t model_count;
    int64_t updated_epoch;
    int64_t balance_minor;
    int64_t converted_minor;
    int64_t total_cost_minor;
    char currency[4];
    char provider[BADGE_WALLET_PROVIDER_NAME];
    char models[BADGE_WALLET_MODEL_COUNT][BADGE_WALLET_MODEL_NAME];
    char message[48];
} badge_wallet_snapshot_t;

bool badge_wallet_receive(const uint8_t *data, size_t size);
void badge_wallet_clear(void);
void badge_wallet_snapshot(badge_wallet_snapshot_t *out);

